"""Run ioswine's 100000-byte Mach message case against the sysroot's libSystem."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from ioswine_probe import REVISION, ROOT

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host

SOURCE_HASH = "661ed083cc1d1343ae8cfb955f9dbcf3d76b1aadd305d34ea0c6b1f0a46139d1"


def build(repo, folder):
    source = subprocess.check_output(["git", "-C", repo, "--no-lazy-fetch", "show",
                                      f"{REVISION}:tests/libsys/mach_test.c"])
    if hashlib.sha256(source).hexdigest() != SOURCE_HASH:
        raise ValueError("unexpected ioswine mach_test.c")
    # Keep upstream declarations and case 6 verbatim. Other cases require
    # unrelated platform services, including a BackBoard display endpoint.
    lines = source.splitlines(keepends=True)
    if not (lines[142].startswith(b"kern_return_t vm_deallocate(") and
            lines[371].startswith(b"    /* 6. complex message:") and
            lines[443].strip() == b'printf("ok 6 complex_msg_ool\\n");' and
            lines[445].startswith(b"    /* 7. MOVE_RECEIVE")):
        raise ValueError("unexpected Mach test boundaries")
    (folder / "ool.c").write_bytes(b"".join(lines[:143]) + b"\nint main(void) {\n    kern_return_t kr;\n"
                                   + b"".join(lines[371:444]) + b"    return 0;\n}\n")
    zig = ROOT / ".venv/Lib/site-packages/ziglang"
    subprocess.run([zig / "zig.exe", "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding",
                    "-nostdlib", "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-O2",
                    "-isystem", zig / "lib/include", "-c", "ool.c", "-o", "ool.o"], cwd=folder, check=True)
    # Use only local tools, as in ioswine_probe. TapLamp's libSystem stub
    # is identical to tests/libsys/libSystem.tbd at the pinned revision.
    lld = shutil.which("ld64.lld")
    link = [lld] if lld else [ROOT / ".cache/rust-lld.exe", "-flavor", "darwin"]
    exe = folder / "ool"
    subprocess.run([*link, "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                    "-fixup_chains", "-e", "_main", "-o", exe, "ool.o",
                    ROOT / "third_party/ioswine/TapLamp/libSystem.tbd"], cwd=folder, check=True)
    return exe


class MachOOL(unittest.TestCase):
    def test_complex_message(self):
        with tempfile.TemporaryDirectory(prefix="iuwp-mach-ool-") as tmp:
            exe = build(options.ioswine, Path(tmp))
            p = subprocess.run([options.host, "--trace", "--sysroot", options.sysroot, "--network", "off",
                                "--timeout-ms", "40000", exe], capture_output=True, timeout=50)
        self.assertEqual((p.returncode, p.stdout), (0, b"ok 6 complex_msg_ool\n"),
                         p.stderr[-1800:].decode(errors="replace"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--ioswine", type=Path, default=ROOT / ".cache/ioswine")
    parser.add_argument("--host", type=Path, default=default_host())
    options, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
