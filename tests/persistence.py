"""Exercise Foundation atomic writes across launches of an installed app."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from ipa import BUILD, ROOT, launcher, package


class Persistence(unittest.TestCase):
    def test_atomic_write(self):
        with tempfile.TemporaryDirectory() as tmp:
            library = Path(tmp) / "apps"
            archive = Path(tmp) / "persistence.ipa"
            identifier = "org.iuwp.persistence"
            package(archive, identifier, image=(BUILD / "persistence").read_bytes())
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", library]
            subprocess.run([*cli, "install", archive], capture_output=True, check=True)
            home = launcher.location(library, identifier) / "data"
            state = home / "Documents/存档/Session 1/state.bin"
            self.assertFalse(state.parent.exists())
            # The second process checks the initial value before replacing it.
            # The shorter second payload also detects an untruncated tail.
            updated = b"next\0\xff\n"
            for phase, expected in (("create", b"first\0revision\n"), ("replace", updated), ("verify", updated)):
                p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, identifier, phase],
                                   capture_output=True, timeout=30)
                self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"persistence ok\n", b""), phase)
                self.assertEqual(state.read_bytes(), expected, phase)
                self.assertEqual(list(state.parent.iterdir()), [state], phase)


if __name__ == "__main__":
    SYSROOT = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
