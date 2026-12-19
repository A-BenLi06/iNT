"""Run the libSystem thread fixtures with signed arm64e callbacks on iOS firmware."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import unittest

from ld64 import ROOT, linker
from taplamp import ZIG

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host


def build_guest(folder, name):
    source = ROOT / "tests/system"
    obj, stub, exe = folder / f"{name}.o", folder / f"{name}.tbd", folder / name
    # Zig's Clang needs explicit PAC options even for the arm64e target.
    subprocess.run([ZIG, "clang", "-target", "arm64e-apple-ios17.0", "-fptrauth-calls",
                    "-fptrauth-returns", "-O2", "-ffreestanding", "-mno-red-zone",
                    "-fno-stack-protector", "-c", source / f"{name}.c", "-o", obj], check=True)

    # Pinned rust-lld rejects arm64e chained fixups. Classic lazy binding
    # requires one additional libSystem export in the temporary stub.
    exports = (source / stub.name).read_text(encoding="utf-8")
    stub.write_text(exports.replace("arm64-ios", "arm64e-ios").replace(
        "symbols: [", "symbols: [ dyld_stub_binder,"), encoding="utf-8")
    subprocess.run([*linker(), "-arch", "arm64e", "-platform_version", "ios", "17.0", "17.0",
                    "-no_fixup_chains", "-no_adhoc_codesign", "-e", "_main", "-o", exe,
                    obj, stub], check=True)
    # LLD drops the arm64e subtype from MH_EXECUTE. Restore the ABI marker
    # used by tests/arm64e.py only after checking Clang's actual object.
    if struct.unpack_from("<III", obj.read_bytes()) != (0xFEEDFACF, 0x0100000C, 2):
        raise AssertionError("expected an arm64e Mach-O object")
    with exe.open("r+b") as image:
        image.seek(8)
        image.write(struct.pack("<I", 0x80000002))
    return exe


class Arm64eThreads(unittest.TestCase):
    def run_guest(self, name):
        with tempfile.TemporaryDirectory(prefix="iuwp-arm64e-") as tmp:
            exe = build_guest(Path(tmp), name)
            p = subprocess.run([HOST, "--sysroot", SYSROOT, "--trace", exe],
                               capture_output=True, timeout=25)
        self.assertEqual((p.returncode, p.stdout), (0, f"{name} ok\n".encode()), p.stderr[-1500:])
        registrations = re.findall(rb"bsdthread_register\[366\] ([0-9a-f]+) ([0-9a-f]+)", p.stderr)
        self.assertEqual(len(registrations), 1)
        pthread, workqueue = (int(pc, 16) for pc in registrations[0])
        self.assertNotEqual(pthread, workqueue)
        # A single valid PAC can be zero. Check the pair together.
        self.assertTrue((pthread | workqueue) >> 47, "unsigned libpthread entry points")
        return p.stderr

    def test_dispatch(self):
        trace = self.run_guest("dispatch")
        self.assertIn(b"workq_kernreturn[368]", trace)
        self.assertIn(b"worker=", trace)

    def test_pthread(self):
        trace = self.run_guest("pthread")
        callbacks = re.findall(rb"bsdthread_create\[360\] ([0-9a-f]+)", trace)
        self.assertEqual(len(callbacks), 42)
        self.assertTrue(any(int(pc, 16) >> 47 for pc in callbacks), "unsigned pthread callbacks")
        self.assertEqual(trace.count(b"bsdthread_terminate[361]"), 42)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    options, rest = parser.parse_known_args()
    HOST, SYSROOT = options.host, options.sysroot
    unittest.main(argv=[sys.argv[0], *rest])
