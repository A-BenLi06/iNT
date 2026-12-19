"""Read a declared iOS app icon and return a small PNG for the desktop library."""
import base64
from io import BytesIO
from itertools import islice
import os
from pathlib import Path
import re
import stat
import struct
import zlib

from PIL import Image, PngImagePlugin

PNG = b"\x89PNG\r\n\x1a\n"
MAX_SIDE = 1024
MAX_BYTES = 5 << 20  # A 1024-square RGBA PNG can be just over 4 MiB.
DEVICES = ("", "~iphone", "~ipad", "~ipod")
VARIANT = re.compile(r"(.+?)(@[123]x)?(" + "|".join(DEVICES[1:]) + r")?\.png")


def _declared(info):
    names = {}
    for device in DEVICES:
        icons = info.get("CFBundleIcons" + device)
        primary = icons.get("CFBundlePrimaryIcon") if isinstance(icons, dict) else None
        for source, suffix, rank in ((info, device, 1), (primary, "", 2)):
            if not isinstance(source, dict):
                continue
            for key in ("CFBundleIconFiles", "CFBundleIconFile", "CFBundleIconName"):
                value = source.get(key + suffix)
                for item in value[:64] if isinstance(value, list) else [value]:
                    if isinstance(item, str) and 0 < len(item) <= 255:
                        stem = item.casefold().removesuffix(".png")
                        if stem and not re.search(r"[/\\:\x00]", stem):
                            names[stem] = max(rank, names.get(stem, 0))
    return names


def _rank(filename, names):
    # Match whole declared stems. A prefix match could pick a notification
    # glyph or an alternate icon belonging to the same asset family.
    match = VARIANT.fullmatch(filename.casefold())
    if not match:
        return 0
    base, scale, device = match.groups("")
    return max(names.get(base + suffix, 0) for suffix in ("", scale, device, scale + device))


def _apple_idat(data, size):
    # ioswine android/surface/src/server/ApplePng.java: CgBI usually has
    # raw deflate, sometimes zlib. Let Pillow handle the PNG row filters.
    for bits in (-15, 15):
        stream = zlib.decompressobj(bits)
        try:
            rows = stream.decompress(data, size + 1)
        except zlib.error:
            continue
        if len(rows) == size and stream.eof and not stream.unused_data:
            return zlib.compress(rows, 1)
    raise ValueError("invalid CgBI data")


def _decode(data):
    if not data.startswith(PNG):
        return None
    png = BytesIO()
    png.write(PNG)
    pos, header, apple = len(PNG), None, False
    compressed = bytearray()
    # Strip ancillary metadata before Pillow can expand compressed profiles
    # or text. Validate chunk bounds and checksums, including the final IEND.
    for _ in range(2048):
        length, kind = struct.unpack_from(">I4s", data, pos)
        end = pos + 8 + length
        crc, = struct.unpack_from(">I", data, end)
        if zlib.crc32(data[pos + 4:end]) != crc:
            return None
        body = data[pos + 8:end]
        if kind == b"CgBI" and pos == len(PNG):
            apple = True
        elif kind == b"IHDR" and header is None:
            width, height, depth, color, method, filters, interlace = struct.unpack(">IIBBBBB", body)
            if not 0 < width <= MAX_SIDE or not 0 < height <= MAX_SIDE or method or filters:
                return None
            if apple and (depth != 8 or color not in (2, 6) or interlace):
                return None
            header = body
            png.write(data[pos:end + 4])
        elif header is None or kind == b"acTL":
            return None
        elif kind == b"IDAT":
            compressed.extend(body)
        elif kind in (b"PLTE", b"tRNS") and not apple:
            png.write(data[pos:end + 4])
        elif kind == b"IEND":
            if length or end + 4 != len(data) or not compressed:
                return None
            if apple:
                compressed = _apple_idat(compressed, height * (1 + width * (4 if color == 6 else 3)))
            PngImagePlugin.putchunk(png, b"IDAT", compressed)
            png.write(data[pos:end + 4])
            break
        elif not kind[0] & 32:  # Unknown critical chunk.
            return None
        pos = end + 4
    else:
        return None
    with Image.open(png, formats=["PNG"]) as image:
        if apple:
            # BGRa is Pillow's premultiplied BGRA raw mode.
            raw = "BGRa" if color == 6 else "BGR"
            return Image.frombytes(image.mode, image.size, image.tobytes(), "raw", raw).convert("RGBA")
        return image.convert("RGBA")


def _primary(folder: Path, info: dict) -> Image.Image | None:
    """Only consider plain files in the installed bundle's top level."""
    if not isinstance(info, dict) or not (names := _declared(info)):
        return None
    try:
        if folder.is_symlink() or folder.is_junction():
            return None
        # Use actual directory entries, never paths supplied by Info.plist.
        with os.scandir(folder) as entries:
            candidates = ((rank, Path(e.path)) for e in entries if (rank := _rank(e.name, names)))
            files = sorted(islice(candidates, 32), reverse=True)
    except OSError:
        return None

    best, score, budget = None, (0, 0), 20 << 20
    for rank, path in files:
        if rank < score[0]:
            break
        try:
            st = path.lstat()
            if (not stat.S_ISREG(st.st_mode) or st.st_nlink != 1 or
                    getattr(st, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT or
                    not 0 < st.st_size <= min(MAX_BYTES, budget)):
                continue
            with path.open("rb") as file:
                if not os.path.samestat(st, os.fstat(file.fileno())):
                    continue
                budget -= st.st_size
                image = _decode(file.read(st.st_size))
            if image and (rank, min(image.size)) > score:
                best, score = image, (rank, min(image.size))
        except (OSError, ValueError, SyntaxError, struct.error, zlib.error):
            continue
    return best


def write_ico(folder: Path, info: dict, destination: Path) -> bool:
    """Only pass re-encoded pixels to the Windows shell, never IPA bytes."""
    image = _primary(folder, info)
    if image is None:
        return False
    side = max(image.size)
    if image.width != image.height:
        square = Image.new("RGBA", (side, side))
        square.paste(image, ((side - image.width) // 2, (side - image.height) // 2))
        image = square
    image = image.resize((256, 256), Image.Resampling.LANCZOS)
    sizes = [(n, n) for n in (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)]
    image.save(destination, format="ICO", sizes=sizes)
    return True


def read_icon(folder: Path, info: dict) -> str | None:
    best = _primary(folder, info)
    if best is None:
        return None
    best.thumbnail((192, 192), Image.Resampling.LANCZOS)
    output = BytesIO()
    best.save(output, format="PNG")
    return base64.b64encode(output.getvalue()).decode("ascii")
