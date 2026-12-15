"""Package a freestanding ARM64 application, install updates and check isolation."""
from pathlib import Path
import plistlib
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"


def package(path, identifier="org.iuwp.counter", title="启动次数 ", image=None, extra=None, xml=False):
    if image is None:
        image = (BUILD / "storage").read_bytes()
    info = dict(CFBundleExecutable="计数器", CFBundleIdentifier=identifier, CFBundleVersion="1")
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        prefix = "Payload/Counter.app/"
        archive.writestr(prefix + "Info.plist", plistlib.dumps(
            info, fmt=plistlib.FMT_XML if xml else plistlib.FMT_BINARY))
        archive.writestr(prefix + "计数器", image)
        archive.writestr(prefix + "title.txt", title.encode())
        if extra:
            archive.writestr(prefix + extra, b"extra")


class Installation(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.library = Path(self.tmp.name) / "应用 数据"
        self.ipa = Path(self.tmp.name) / "demo.ipa"

    def invoke(self, *args, code=0):
        result = subprocess.run([sys.executable, ROOT / "tools/ipa.py", "--library", self.library, *args],
                                capture_output=True, timeout=20)
        self.assertEqual(result.returncode, code, (result.stdout, result.stderr))
        self.assertNotIn(b"Traceback", result.stderr)
        return result.stdout

    def test_update(self):
        for identifier in ("org.iuwp.one", "org.iuwp.two"):
            package(self.ipa, identifier)
            self.invoke("install", self.ipa)
            for expected in (1, 2):
                self.assertEqual(self.invoke("run", identifier), f"启动次数 {expected}\n".encode())
        binary = (BUILD / "storage").read_bytes()
        fat = struct.pack(">7I", 0xcafebabe, 1, 0x100000c, 0, 28, len(binary), 0) + binary
        package(self.ipa, "org.iuwp.one", "updated ", fat, xml=True)
        self.invoke("install", self.ipa)
        self.assertEqual(self.invoke("run", "org.iuwp.one"), b"updated 3\n")
        self.assertEqual(self.invoke("run", "org.iuwp.two"), "启动次数 3\n".encode())
        self.assertEqual(self.invoke("run", "--dyld", BUILD / "linker-probe", "org.iuwp.one"),
                         b"updated 4\n")

    def test_failed_update(self):
        package(self.ipa)
        self.invoke("install", self.ipa)
        for path in ["../outside", "TITLE.txt", "C:drive", "CON", "x\\..\\outside"]:
            with self.subTest(path=path):
                package(self.ipa, extra=path)
                # Windows zipfile converts backslashes before the upstream path check.
                self.invoke("install", self.ipa, code=1 if ".." in path else 125)
        encrypted = struct.pack("<8I6I", 0xfeedfacf, 0x100000c, 0, 2, 1, 24, 0, 0,
                                0x2c, 24, 0, 0, 1, 0)
        package(self.ipa, image=encrypted)
        self.invoke("install", self.ipa, code=2)
        self.assertEqual(self.invoke("run", "org.iuwp.counter"), "启动次数 1\n".encode())


if __name__ == "__main__":
    package(BUILD / "counter.ipa")
    unittest.main(verbosity=2)
