"""Desktop app-icon decoding without installing or launching an IPA."""
import base64
from io import BytesIO
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

from PIL import Image, PngImagePlugin

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.ipa_icons import read_icon


def apple_png(rows, color=6, bits=-15):
    # A two-pixel image with split IDAT, like ioswine's AppIconsTest.
    out = BytesIO()
    out.write(b"\x89PNG\r\n\x1a\n")
    compressor = zlib.compressobj(wbits=bits)
    packed = compressor.compress(rows) + compressor.flush()
    header = struct.pack(">IIBBBBB", 2, 1, 8, color, 0, 0, 0)
    for kind, data in ((b"CgBI", b"\x50\x00\x20\x02"), (b"IHDR", header), (b"iDOT", bytes(28)),
                       (b"IDAT", packed[:2]), (b"IDAT", packed[2:]), (b"IEND", b"")):
        PngImagePlugin.putchunk(out, kind, data)
    return out.getvalue()


class Icons(unittest.TestCase):
    def setUp(self):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory())) / "应用.app"
        self.folder.mkdir()

    def png(self, name, size, color):
        Image.new("RGBA", size, color).save(self.folder / name, "PNG")

    def icon(self, info):
        encoded = read_icon(self.folder, info)
        self.assertIsInstance(encoded, str)
        with Image.open(BytesIO(base64.b64decode(encoded, validate=True)), formats=["PNG"]) as image:
            self.assertFalse(image.info)
            return image.copy()

    def test_primary_variants(self):
        self.png("小.png", (40, 40), "black")
        self.png("Main@2x.png", (120, 120), "green")
        self.png("Main@3x~iphone.png", (180, 180), "red")
        self.png("MainNotification.png", (300, 300), "pink")
        self.png("Alternate.png", (512, 512), "blue")
        info = {"CFBundleIcons": {"CFBundlePrimaryIcon": {"CFBundleIconFiles": ["小", "Main.png"]},
                                 "CFBundleAlternateIcons": {"X": {"CFBundleIconFiles": ["Alternate"]}}},
                "CFBundleIconFile": "Alternate.png"}
        image = self.icon(info)
        self.assertEqual(image.size, (180, 180))
        self.assertEqual(image.getpixel((0, 0)), (255, 0, 0, 255))

    def test_device_and_legacy(self):
        self.png("图标@2x~ipad.PNG", (480, 240), (0, 255, 0, 128))
        for info in ({"CFBundleIcons~ipad": {"CFBundlePrimaryIcon": {"CFBundleIconName": "图标"}}},
                     {"CFBundleIconFiles~ipad": ["图标~ipad"]}, {"CFBundleIconFile": "图标.png"},
                     {"CFBundleIconFiles": [None, 12, "图标@2x~ipad.PNG"]}):
            with self.subTest(info=info):
                image = self.icon(info)
                self.assertEqual(image.size, (192, 96))
                self.assertEqual(image.getpixel((10, 10)), (0, 255, 0, 128))

    def test_no_unrelated_files_or_escapes(self):
        self.png("Icon.png", (12, 12), "red")
        self.png("../Outside.png", (12, 12), "black")
        for info in ({}, None, {"CFBundleIcons": {"CFBundlePrimaryIcon": "Icon"}},
                     {"CFBundleIconFiles": ["../Outside.png", r"..\Outside.png",
                                            str(self.folder / "Icon.png"), "Icon.png:stream", "Ic"]}):
            self.assertIsNone(read_icon(self.folder, info))

    def test_symlink(self):
        self.png("../Outside.png", (12, 12), "red")
        try:
            (self.folder / "Icon.png").symlink_to(self.folder.parent / "Outside.png")
        except OSError as error:
            self.skipTest(str(error))
        self.assertIsNone(read_icon(self.folder, {"CFBundleIconFile": "Icon.png"}))

    def test_bad_data_and_limits(self):
        self.png("TooWide.png", (4096, 1), "red")
        self.png("Valid.png", (12, 12), "blue")
        valid = (self.folder / "Valid.png").read_bytes()
        (self.folder / "Broken.png").write_bytes(valid[:-1])
        (self.folder / "Invalid.png").write_bytes(valid[:-1] + b"\0")
        (self.folder / "Large.png").write_bytes(valid + bytes(6 << 20))
        (self.folder / "Fake.png").write_bytes(b"not a png")
        info = {"CFBundleIconFiles": ["TooWide", "Broken", "Invalid", "Large", "Fake"]}
        self.assertIsNone(read_icon(self.folder, info))
        info["CFBundleIconFiles"].append("Valid")
        self.assertEqual(self.icon(info).getpixel((0, 0)), (0, 0, 255, 255))

    def test_apple_png(self):
        icon = self.folder / "Icon.png"
        info = {"CFBundleIconFile": "Icon.png"}
        # Sub-filtered premultiplied BGRA. The second pixel is opaque blue.
        icon.write_bytes(apple_png(bytes([1, 0, 0, 128, 128, 255, 0, 128, 127])))
        image = self.icon(info)
        self.assertEqual(image.getpixel((0, 0)), (255, 0, 0, 128))
        self.assertEqual(image.getpixel((1, 0)), (0, 0, 255, 255))
        icon.write_bytes(apple_png(bytes([0, 3, 5, 7, 11, 13, 17]), color=2, bits=15))
        self.assertEqual(self.icon(info).getpixel((1, 0)), (17, 13, 11, 255))
        for rows in (bytes(8), bytes(10), bytes(1 << 20), b"\x05" + bytes(8)):
            icon.write_bytes(apple_png(rows))
            self.assertIsNone(read_icon(self.folder, info))


if __name__ == "__main__":
    unittest.main()
