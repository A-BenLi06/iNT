"""Exercise demand paging against a small dyld_v1 mapping fixture."""
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

BUILD = Path(__file__).resolve().parents[1] / "build"
BASE = 0x180000000
PAGE = 16384
SUB_ID = bytes(range(16))


def header(pages, mappings, identifier):
    buf = bytearray(PAGE * pages)
    buf[:16] = b"dyld_v1   arm64\0"
    buf[0x58:0x68] = identifier
    struct.pack_into("<II", buf, 0x10, 0x200, len(mappings))
    struct.pack_into("<QQ", buf, 0xe0, BASE, PAGE * 64)
    struct.pack_into("<II", buf, 0x138, 0x400, len(mappings))
    for i, (addr, n, file_page, slide, prot) in enumerate(mappings):
        struct.pack_into("<QQQII", buf, 0x200 + i * 32, addr, PAGE * n, file_page * PAGE, prot, prot)
        struct.pack_into("<6QII", buf, 0x400 + i * 56, addr, PAGE * n, file_page * PAGE,
                         slide, 28 if slide else 0, 0, prot, prot)
    return buf


def subcache(main, offset, suffix, identifier=SUB_ID):
    struct.pack_into("<II", main, 0x188, 0x600, 1)
    struct.pack_into("<16sQ32s", main, 0x600, identifier, offset, suffix)


class Cache(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "dyld_shared_cache_arm64"
        self.main = header(1, [(BASE, 1, 0, 0, 1)], bytes(16))
        subcache(self.main, PAGE, b".01.data")
        self.sub = header(3, [(BASE + PAGE, 1, 0, 0, 1), (BASE + 2 * PAGE, 2, 1, 0x800, 3)], SUB_ID)
        struct.pack_into("<IIIIQHH", self.sub, 0x800, 5, PAGE, 2, 0, BASE, 0, 0)
        struct.pack_into("<QQ", self.sub, PAGE, (1 << 52) | 128, 64)
        # This page needs PAC support and must be untouched until faulted in.
        struct.pack_into("<Q", self.sub, PAGE * 2, 1 << 63)

    def launch(self, *args):
        self.path.write_bytes(self.main)
        Path(str(self.path) + ".01.data").write_bytes(self.sub)
        return subprocess.run([BUILD / "iuwp.exe", "--cache", self.path, BUILD / "cache", *args],
                              capture_output=True, timeout=10)

    def test_read_and_slide(self):
        for _ in range(2):
            p = self.launch()
            self.assertEqual((p.returncode, p.stdout, p.stderr), (0, b"dyld_v1", b""))
            self.assertEqual(Path(str(self.path) + ".01.data").read_bytes(), self.sub)

    def test_permissions(self):
        p = self.launch("write")
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"UC_ERR_WRITE_PROT", p.stderr)

    def test_auth_page(self):
        p = self.launch("pac")
        self.assertEqual(p.returncode, 125)
        self.assertIn(b"ARM64e PAC", p.stderr)

    def test_uuid(self):
        self.sub[0x58] ^= 1
        self.assertIn(b"UUID mismatch", self.launch().stderr)

    def test_slide_bounds(self):
        struct.pack_into("<H", self.sub, 0x818, PAGE - 4)
        self.assertIn(b"slide chain", self.launch().stderr)

    def test_bad_suffix(self):
        subcache(self.main, PAGE, b"../other")
        self.assertIn(b"subcache suffix", self.launch().stderr)

    def test_truncated_subcache(self):
        self.sub.pop()
        self.assertIn(b"range outside file", self.launch().stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
