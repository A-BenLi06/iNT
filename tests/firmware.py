"""Optional integration tests. Supply a locally extracted Apple system directory."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from ipa import BUILD, ROOT, package


class Firmware(unittest.TestCase):
    def test_dispatch(self):
        p = subprocess.run([BUILD / "iuwp.exe", "--sysroot", SYSROOT, BUILD / "dispatch"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"dispatch ok\n", b""))

    def test_foundation(self):
        p = subprocess.run([BUILD / "iuwp.exe", "--sysroot", SYSROOT, BUILD / "foundation", "Straße 你好"],
                           capture_output=True, timeout=20)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, "STRASSE 你好\n".encode(), b""))

    def test_system_libraries(self):
        runner = [BUILD / "iuwp.exe", "--sysroot", SYSROOT]
        p = subprocess.run([*runner, BUILD / "system"], capture_output=True, timeout=15)
        self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"IUWPProbe 42 - -\n", b""))
        with tempfile.TemporaryDirectory() as home:
            p = subprocess.run([*runner, "--home", home, BUILD / "system", "你好"],
                               capture_output=True, timeout=15)
            self.assertEqual((p.returncode, p.stdout, p.stderr),
                             (0, "IUWPProbe 42 /Data 你好\n".encode(), b""))

    def test_installed_ipa(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            ipa = folder / "counter.ipa"
            package(ipa)
            cli = [sys.executable, ROOT / "tools/ipa.py", "--library", folder / "apps"]
            subprocess.run([*cli, "install", ipa], capture_output=True, check=True)
            for i in (1, 2):
                p = subprocess.run([*cli, "run", "--sysroot", SYSROOT, "org.iuwp.counter"],
                                   capture_output=True, timeout=15)
                self.assertEqual((p.returncode, p.stdout, p.stderr),
                                 (0, f"启动次数 {i}\n".encode(), b""))


if __name__ == "__main__":
    SYSROOT = Path(sys.argv.pop(1)).resolve(strict=True)
    unittest.main()
