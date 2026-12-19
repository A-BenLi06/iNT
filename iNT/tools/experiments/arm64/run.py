"""Build a fixed Darwin TLS fixture and test its Windows ARM64 trap adapter."""
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
OUT = ROOT / "build/arch-arm64"
ZIG = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tests"))
from arm64 import check_pe
from tools.ipa import default_host, native_machine


def build(*args):
    subprocess.run([ZIG, *args], cwd=ROOT, check=True)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    guest = OUT / "environment"
    obj = guest.with_suffix(".o")
    build("cc", "-target", "aarch64-ios", "-c", "-O2", "-ffreestanding", "-mno-red-zone",
          "-fno-stack-protector", "tests/guest/environment.c", "-o", obj)
    build("build-exe", obj, "-target", "aarch64-ios", f"-L{ZIG.parent}/lib/libc/darwin",
          "-fentry=_main", "-fno-compiler-rt", f"-femit-bin={guest}")
    # Only this trusted, freestanding fixture can run in the native process.
    data = guest.read_bytes()
    (OUT / "fixture.inc").write_text(",".join(map(str, data)), encoding="ascii")
    host = default_host()
    subprocess.run([host, guest], cwd=OUT, check=True, timeout=15)
    native = native_machine() == 0xaa64
    result = {"fixture_sha256": sha256(data).hexdigest(), "translated_control": host.name,
              "control_exit": 0, "native_executed": native}
    for arch in (["arm64"] if native else ["x64", "arm64"]):
        exe = OUT / f"tls-{arch}.exe"
        target = "aarch64" if arch == "arm64" else "x86_64"
        libs = [] if arch == "arm64" else ["-Ibuild/x64/include", "build/x64/unicorn.a"]
        build("c++", "-target", f"{target}-windows-gnu", "-std=c++20", "-O2", "-Wall", "-Wextra",
              "-Isrc", "-Ithird_party/idroid", f"-I{OUT}", HERE / "tls.cpp", *libs,
              "-lbcrypt", "-lws2_32", "-liphlpapi", "-lcrypt32", "-o", exe)
        check_pe(exe, 0xaa64 if arch == "arm64" else 0x8664)
        result[exe.name] = sha256(exe.read_bytes()).hexdigest()
        if (arch == "arm64") == native:
            run = subprocess.run([exe], cwd=OUT, capture_output=True, text=True, timeout=15)
            if run.returncode:
                raise RuntimeError(f"{exe.name} exit {run.returncode}: {run.stdout} {run.stderr}")
            result["probe"] = json.loads(run.stdout)
    report = json.dumps(result, indent=2)
    (OUT / "verification.json").write_text(report + "\n", encoding="utf-8")
    print(report)


if __name__ == "__main__":
    main()
