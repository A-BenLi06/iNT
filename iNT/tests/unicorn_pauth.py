"""Compare the two ARM64 PAC helpers from the pinned Unicorn tree after build.ps1."""

from pathlib import Path
import os
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
ZIG = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
REPO = ROOT / ".cache/unicorn-src"
HELPER = "qemu/target/arm/pauth_helper.c"

PRELUDE = """
#include <stdint.h>
#include <stddef.h>
#ifdef __x86_64__
#define HOST_I386 1
#include <tmmintrin.h>
#include <cpuid.h>
#endif
#define container_of(p, type, field) ((type *)((char *)(p) - offsetof(type, field)))
#define lowbits(n) ((UINT64_C(1) << (n)) - 1)
#define extract64(x, s, n) (((uint64_t)(x) >> (s)) & lowbits(n))
#define extract32(x, s, n) (((uint32_t)(x) >> (s)) & lowbits(n))
#define MAKE_64BIT_MASK(s, n) (lowbits(n) << (s))
static uint64_t rol64(uint64_t x, int n) { return (x << n) | (x >> (64 - n)); }
struct ARMPACKey { uint64_t lo, hi; };
"""

CHECK = """
int main() {
    static ARMCPU cpu{}, fallback{};
    fallback.pauth_checked = true; // force the old CPU path even on SSSE3 hosts
    for (uint64_t i = 0; i < 65536; ++i) {
        for (int row = 0; row < 64; row += 16) {
            uint64_t x = i << row;
            if (original::pac_mult(x) != patched::pac_mult(x)) return 1;
        }
        uint64_t x = i * UINT64_C(0x9e3779b97f4a7c15);
        uint64_t m = rol64(~x, 27);
        // The optimized helper keeps the five forward modifiers. Verify
        // each value independently against the upstream reverse sequence.
        uint64_t mods[5], current = m;
        for (int j = 0; j < 5; ++j) {
            mods[j] = current;
            current = patched::tweak_shuffle(current);
        }
        for (int j = 4; j >= 0; --j) {
            current = original::tweak_inv_shuffle(current);
            if (current != mods[j]) return 6;
        }
        ARMPACKey k = {rol64(x, 9), x ^ (m >> 1)};
        uint64_t expected = original::pauth_computepac(x, m, k);
        if (expected != patched::pauth_computepac(x, m, k)) return 2;
        if (expected != patched::pauth_cached(&cpu.env, x, m, k) ||
            expected != patched::pauth_cached(&cpu.env, x, m, k)) return 3;
        if (expected != patched::pauth_cached(&fallback.env, x, m, k)) return 7;
#ifdef HOST_I386
        if (!i) {
            unsigned a, b, c, d;
            bool supported = __get_cpuid(1, &a, &b, &c, &d) && (c & bit_SSSE3);
            if (!cpu.pauth_checked || cpu.pauth_ssse3 != supported) return 8;
        }
#endif
        // The key is not part of the slot index. Changing either half
        // must invalidate a hit even when the other inputs stay identical.
        k.lo ^= 1;
        if (original::pauth_computepac(x, m, k) != patched::pauth_cached(&cpu.env, x, m, k)) return 4;
        k.hi ^= 1;
        if (original::pauth_computepac(x, m, k) != patched::pauth_cached(&cpu.env, x, m, k)) return 5;
    }
}
"""


def main():
    build = (ROOT / "tools/build-unicorn.ps1").read_text(encoding="utf-8")
    rev = re.search(r"^\$revision = '([0-9a-f]{40})'", build, re.M)[1]
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        env = dict(os.environ, GIT_INDEX_FILE=str(tmp / "index"))

        def git(*args, **kwargs):
            return subprocess.check_output(["git", "-C", REPO, *args], env=env, **kwargs)

        def helpers(revision, name):
            code = git("show", f"{revision}:{HELPER}").decode()
            start = code.index("static uint64_t pac_cell_shuffle(")
            end = code.index("static uint64_t pauth_addpac(")
            return f"namespace {name} {{\n{code[start:end]}\n}}\n"

        git("-c", "core.sparseCheckout=false", "read-tree", rev)
        patch = (ROOT / "tools/unicorn/arm64-hotpaths.patch").read_bytes()
        git("apply", "--cached", "--whitespace=error", "-", input=patch.replace(b"\r\n", b"\n"))
        # Supply only the enclosing CPU fields used by the real helper.
        # Declare the C tag at file scope so C++ sees it outside ARMCPU.
        cpu = git("show", ":qemu/target/arm/cpu.h").decode()
        memo, slots = re.search(r"(struct PAuthMemo \{[^}]+\}) (pauth_memo\[\d+\];)", cpu).groups()
        layout = f"{memo};\nstruct CPUARMState {{}};\nstruct ARMCPU {{ CPUARMState env; PAuthMemo {slots} bool pauth_checked, pauth_ssse3; }};\n"
        src = PRELUDE + layout + helpers(rev, "original") + helpers("", "patched") + CHECK
        (tmp / "check.cpp").write_text(src, encoding="utf-8")
        subprocess.run([ZIG, "c++", "-O2", "-I", ROOT / "tools/unicorn", "check.cpp", "-o", "check.exe"], cwd=tmp, check=True)
        subprocess.run([tmp / "check.exe"], cwd=tmp, check=True)
        print("Unicorn PAC matched for 262144 single-row inputs and 65536 modifier sequences and full computations")


if __name__ == "__main__":
    main()
