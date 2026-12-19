"""Check real Foundation defaults in independent installations and processes."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from ipa import BUILD, HOST, ROOT, package


class Defaults(unittest.TestCase):
    def test_persistent_domains(self):
        with tempfile.TemporaryDirectory() as tmp:
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            first, second = "org.iuwp.defaults.a", "org.iuwp.defaults.b"
            image = (BUILD / "defaults").read_bytes()
            for identifier in (first, second):
                archive = Path(tmp) / (identifier + ".ipa")
                package(archive, identifier, image=image)
                subprocess.run([*cli, "install", archive], capture_output=True, check=True)

            def launch(identifier, *arguments):
                p = subprocess.run([*cli, "run", "--host", args.host, "--sysroot", args.sysroot,
                                    identifier, *arguments], capture_output=True, timeout=30)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"defaults ok\n", b""),
                                 (identifier, arguments))

            # Identical binaries use the same key. A fresh process must see
            # its own application's value after every change in either app.
            original, updated, other = "第 12 页 📕", "页 4", "Book B"
            launch(first, "expect")
            launch(first, "set", original)
            launch(second, "expect")
            launch(second, "set", other)
            launch(first, "expect", original)
            launch(first, "set", updated)
            launch(first, "expect", updated)
            launch(second, "expect", other)
            launch(first, "remove")
            launch(first, "expect")
            launch(second, "expect", other)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sysroot", type=Path)
    parser.add_argument("--host", type=Path, default=HOST)
    args, remaining = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *remaining])
