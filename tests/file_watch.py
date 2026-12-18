"""Run a real libdispatch regular-file source with a locally extracted iOS sysroot."""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

from ld64 import ROOT, linker

sys.path.insert(0, str(ROOT))
from tools.ipa import default_host


def build(folder):
    zig = ROOT / ".venv/Lib/site-packages/ziglang/zig.exe"
    source = ROOT / "tests/system/file_watch.c"
    obj, exe = folder / "watch.o", folder / "watch"
    subprocess.run([zig, "clang", "-target", "arm64-apple-ios17.0", "-ffreestanding", "-nostdlib",
                    "-fno-stack-protector", "-Wall", "-Wextra", "-Werror", "-O2", "-c", source, "-o", obj],
                   check=True)
    subprocess.run([*linker(), "-arch", "arm64", "-platform_version", "ios", "17.0", "17.0",
                    "-fixup_chains", "-e", "_main", "-o", exe, obj, source.with_suffix(".tbd")], check=True)
    return exe


class FileWatch(unittest.TestCase):
    def test_regular_file(self):
        with tempfile.TemporaryDirectory(prefix="iuwp-file-watch-") as temp:
            folder = Path(temp)
            exe = build(folder)
            home = folder / "data"
            home.mkdir()
            (home / "watch.txt").write_bytes(b"seed")
            result = subprocess.run([options.host, "--trace", "--sysroot", options.sysroot, "--home", home,
                                     "--network", "off", "--timeout-ms", "40000", exe],
                                    capture_output=True, timeout=50)
            self.assertEqual(result.returncode, 0, result.stderr[-2000:].decode(errors="replace"))
            self.assertEqual(result.stdout, b"file watch ok\n")
            # The registration callback itself can run even when the kernel
            # rejects the add. Verify the O_EVTONLY descriptor, EV_ADD,
            # re-enablement and EV_DELETE in the real libdispatch calls.
            opened = re.search(rb"open\[5\] \w+ 8000 \w+ path=/Data/watch\.txt -> (\w+)", result.stderr)
            self.assertIsNotNone(opened)
            fd = opened[1]
            self.assertRegex(result.stderr, rb"read\[3\] " + fd + rb" \w+ 1 -> errno 9")
            changes = re.findall(rb"kevent_qos\[374\][^\n]*?change\(id=" + fd +
                                 rb" filter=-4 flags=(\w+) fflags=67 qos=\w+ err=(\d+)\)", result.stderr)
            self.assertGreaterEqual(len(changes), 5, changes)
            self.assertTrue(all(error == b"0" for _, error in changes), changes)
            flags = [int(value, 16) for value, _ in changes]
            self.assertTrue(flags[0] & 1 and flags[-1] & 2, flags)
            self.assertTrue(all(value & 4 for value in flags[1:-1]), flags)
            self.assertRegex(result.stderr, rb"rename\[128\] \w+ \w+ path=/Data/watch\.txt path=/Data/renamed\.txt -> 0")
            self.assertRegex(result.stderr, rb"unlink\[10\] \w+ path=/Data/renamed\.txt -> 0")
            self.assertFalse((home / "watch.txt").exists())
            self.assertFalse((home / "renamed.txt").exists())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=default_host())
    options, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
