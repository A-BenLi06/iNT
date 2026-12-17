"""Load signed ARM64 dependencies from an installed IPA using system dyld."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

from ipa import BUILD, HOST, ROOT, package


class Frameworks(unittest.TestCase):
    def launch(self, sample, *, seed=False):
        with tempfile.TemporaryDirectory() as tmp:
            inputs = BUILD / "frameworks"
            identifier = "org.iuwp.frameworks"
            archive = Path(tmp) / "frameworks.ipa"
            package(archive, identifier, image=(inputs / sample).read_bytes(),
                    library=(inputs / f"{sample}.dylib").read_bytes())
            if seed:
                with zipfile.ZipFile(archive, "a") as ipa:
                    ipa.write(inputs / "seed.dylib", "Payload/Counter.app/Frameworks/seed.dylib")
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", Path(tmp) / "apps"]
            subprocess.run([*cli, "install", archive], capture_output=True, check=True)
            return subprocess.run([*cli, "run", "--host", HOST, "--sysroot", SYSROOT, identifier],
                                  capture_output=True, timeout=30)

    def test_executable_path(self):
        # The library's initializer adds 7 to each call. The executable
        # calls add(1, 2) from its initializer and add(previous, 3) in main.
        p = self.launch("direct")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (20, b"", b""))

    def test_rpath(self):
        p = self.launch("rpath")
        self.assertEqual((p.returncode, p.stdout, p.stderr), (20, b"", b""))

    def test_loader_path(self):
        # @rpath/libadd.dylib depends on its sibling @loader_path/seed.dylib.
        # Initializers must run in dependency order: 11, then 11 + 3, then 17.
        p = self.launch("nested", seed=True)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (34, b"", b""))

    def test_missing_dependency(self):
        p = self.launch("nested")
        self.assertEqual(p.returncode, 125, p.stderr)
        self.assertIn(b"@loader_path/seed.dylib", p.stderr)


if __name__ == "__main__":
    SYSROOT = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
