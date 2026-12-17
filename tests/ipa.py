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


def package(path, identifier="org.iuwp.counter", title="启动次数 ", image=None, extra=None, xml=False, library=None):
    if image is None:
        image = (BUILD / "storage").read_bytes()
    info = dict(CFBundleExecutable="计数器", CFBundleIdentifier=identifier, CFBundleVersion="1")
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        prefix = "Payload/Counter.app/"
        archive.writestr(prefix + "Info.plist", plistlib.dumps(
            info, fmt=plistlib.FMT_XML if xml else plistlib.FMT_BINARY))
        archive.writestr(prefix + "计数器", image)
        archive.writestr(prefix + "title.txt", title.encode())
        if library is not None:
            archive.writestr(prefix + "Frameworks/libadd.dylib", library)
        if extra:
            archive.writestr(prefix + extra, b"extra")


def authenticated_image(pointer_format):
    # LLD emits PTR_64. Convert the two test relocations to the arm64e ABI.
    # The PACIBSP, BLRAAZ and RETAB instructions are produced by Clang.
    image = bytearray((BUILD / "pac-template").read_bytes())
    struct.pack_into("<I", image, 8, 0x80000002)
    pos = 32
    segments = []
    for _ in range(struct.unpack_from("<I", image, 16)[0]):
        cmd, size = struct.unpack_from("<II", image, pos)
        if cmd == 0x19:
            va, _, offset, _ = struct.unpack_from("<4Q", image, pos + 24)
            segments.append((va, offset))
            if image[pos + 8:pos + 15] == b"__TEXT\0":
                base = va
        elif cmd == 0x80000034:
            fixups, = struct.unpack_from("<I", image, pos + 8)
        pos += size
    starts = fixups + struct.unpack_from("<I", image, fixups + 4)[0]
    for i, (_, offset) in enumerate(segments):
        record, = struct.unpack_from("<I", image, starts + 4 + i * 4)
        if not record:
            continue
        header = starts + record
        assert struct.unpack_from("<H", image, header + 6)[0] == 2
        struct.pack_into("<H", image, header + 6, pointer_format)
        slot = offset + struct.unpack_from("<H", image, header + 22)[0]
        raw, = struct.unpack_from("<Q", image, slot)
        assert raw >> 63 == 1 and raw & 0xffffff == 0
        distance = ((raw >> 51) & 0xfff) * 4
        assert distance and distance % 8 == 0
        struct.pack_into("<Q", image, slot, (3 << 62) | ((distance // 8) << 51))
        target, = struct.unpack_from("<Q", image, slot + distance)
        assert base <= target < base + len(image)
        if pointer_format != 1:
            struct.pack_into("<Q", image, slot + distance, target - base)
        return image
    raise AssertionError("missing arm64e test fixups")


class Installation(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.library = Path(self.tmp.name) / "应用 数据"
        self.ipa = Path(self.tmp.name) / "demo.ipa"

    def invoke(self, *args, code=0, reason=None):
        result = subprocess.run([sys.executable, ROOT / "tools/ipa.py", "--library", self.library, *args],
                                capture_output=True, timeout=20)
        self.assertEqual(result.returncode, code, (result.stdout, result.stderr))
        self.assertNotIn(b"Traceback", result.stderr)
        if reason:
            self.assertIn(reason, result.stderr)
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

    def test_initializers(self):
        package(self.ipa, image=(BUILD / "start").read_bytes(),
                library=(BUILD / "libinit.dylib").read_bytes())
        self.invoke("install", self.ipa)
        # Library sets 7, executable computes 1+2+7, then main adds 3+7.
        self.invoke("run", "org.iuwp.counter", code=20)

    def test_chained_pointers(self):
        image = bytearray((BUILD / "chain").read_bytes())
        library = (BUILD / "libadd.dylib").read_bytes()
        package(self.ipa, image=image, library=library)
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", "a", "b", code=58)
        pos = 32
        for _ in range(struct.unpack_from("<I", image, 16)[0]):
            cmd, size = struct.unpack_from("<II", image, pos)
            if cmd == 0x19 and image[pos + 8:pos + 15] == b"__DATA\0":
                data, = struct.unpack_from("<Q", image, pos + 40)
                break
            pos += size
        else:
            self.fail("no data segment")
        # Advance to the final four bytes of a 16 KiB page. An 8-byte fixup must fail.
        raw, = struct.unpack_from("<Q", image, data)
        struct.pack_into("<Q", image, data, raw | (0xfff << 51))
        package(self.ipa, image=image, library=library)
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", code=125, reason=b"chained fixup exceeds page")

    def test_authenticated_call(self):
        library = (BUILD / "libadd.dylib").read_bytes()
        for pointer_format in (1, 9, 12):
            with self.subTest(pointer_format=pointer_format):
                package(self.ipa, image=authenticated_image(pointer_format), library=library)
                self.invoke("install", self.ipa)
                self.invoke("run", "org.iuwp.counter", code=56)

    def test_apple_file_identity(self):
        package(self.ipa, image=(BUILD / "bootstrap").read_bytes())
        self.invoke("install", self.ipa)
        data = self.invoke("run", "--dyld", BUILD / "linker-probe", "org.iuwp.counter")
        self.assertEqual(len(data), 256)

    def test_guest_file_mapping(self):
        package(self.ipa, image=(BUILD / "filemap").read_bytes(),
                library=(BUILD / "libadd.dylib").read_bytes())
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", code=42)
        self.invoke("run", "--dyld", BUILD / "linker-probe", "org.iuwp.counter", code=42)

    def test_guest_directory_entries(self):
        package(self.ipa, image=(BUILD / "direntries").read_bytes(),
                library=(BUILD / "libadd.dylib").read_bytes())
        self.invoke("install", self.ipa)
        self.assertEqual(self.invoke("run", "org.iuwp.counter"), b"")

    def test_embedded_dylib(self):
        image = (BUILD / "import").read_bytes()
        library = (BUILD / "libadd.dylib").read_bytes()
        # FAT64 wrapper around the library exercises the ioswine slice selector.
        fat = struct.pack(">IIIIQQII", 0xcafebabf, 1, 0x100000c, 0, 40, len(library), 3, 0) + library
        package(self.ipa, image=image, library=fat)
        self.invoke("install", self.ipa)
        self.invoke("run", "org.iuwp.counter", code=56)
        self.invoke("run", "org.iuwp.counter", "a", "b", code=58)
        broken = bytearray(image)
        pos = 32
        for _ in range(struct.unpack_from("<I", image, 16)[0]):
            cmd, size = struct.unpack_from("<II", image, pos)
            if cmd == 0x80000022:
                start, length = struct.unpack_from("<II", image, pos + 16)
                broken[start:start + length] = b"\x72" + b"\x80" * (length - 1)
                break
            pos += size
        else:
            self.fail("guest has no classic bind stream")
        for source, lib, reason in [
            (image, None, b"unavailable library"),
            (image.replace(b"_add\0", b"_sub\0"), library, b"missing export"),
            (image, fat[:40], b"invalid universal binary"),
            (broken, library, b"dyld LEB overflow"),
        ]:
            with self.subTest(reason=reason):
                package(self.ipa, image=source, library=lib)
                self.invoke("install", self.ipa)
                self.invoke("run", "org.iuwp.counter", code=125, reason=reason)


if __name__ == "__main__":
    package(BUILD / "counter.ipa")
    for sample, name, identifier, title in (
        ("system", "Runtime", "org.iuwp.runtime", "Objective-C"),
        ("views", "ViewProbe", "org.iuwp.views", "UIKit Views"),
        ("uikit", "UIKitProbe", "org.iuwp.uikit", "UIKit"),
    ):
        with zipfile.ZipFile(BUILD / f"{sample}.ipa", "w", zipfile.ZIP_DEFLATED) as archive:
            folder = f"Payload/{name}.app/"
            info = dict(CFBundleExecutable=name, CFBundleIdentifier=identifier, CFBundleName=name,
                        CFBundleDisplayName=title, CFBundleVersion="1", CFBundlePackageType="APPL",
                        CFBundleShortVersionString="1.0", LSRequiresIPhoneOS=True, UIDeviceFamily=[1, 2],
                        MinimumOSVersion="17.0")
            archive.writestr(folder + "Info.plist", plistlib.dumps(info, fmt=plistlib.FMT_BINARY))
            archive.write(BUILD / sample, folder + name)
    unittest.main(verbosity=2)
