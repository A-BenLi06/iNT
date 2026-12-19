"""Package the self-contained __text of the ABI probe as an MH_DYLINKER."""
from pathlib import Path
from struct import pack, pack_into, unpack_from

BUILD = Path(__file__).resolve().parents[1] / "build"


def code(obj):
    ncmds, = unpack_from("<I", obj, 16)
    offset = 32
    for _ in range(ncmds):
        cmd, size = unpack_from("<II", obj, offset)
        if cmd == 0x19:
            for pos in range(offset + 72, offset + size, 80):
                name, _, _, length, start, _, _, relocations = unpack_from("<16s16sQQIIII", obj, pos)
                if name.rstrip(b"\0") == b"__text":
                    if relocations or start + length > len(obj):
                        raise ValueError("expected self-contained assembler output")
                    return obj[start:start + length]
        offset += size
    raise ValueError("missing probe code")


def main():
    text = code((BUILD / "linker.o").read_bytes())
    image = bytearray(32768)
    entry = 1024
    if not text or entry + len(text) > len(image):
        raise ValueError("invalid probe length")
    text_segment = pack("<II16sQQQQIIII", 0x19, 152, b"__TEXT", 0, 16384,
                        0, 16384, 5, 5, 1, 0)
    section = pack("<16s16sQQ8I", b"__text", b"__TEXT", entry, len(text),
                   entry, 2, 0, 0, 0x80000400, 0, 0, 0)
    thread = bytearray(288)
    pack_into("<4I", thread, 0, 5, len(thread), 6, 68)
    pack_into("<Q", thread, 16 + 32 * 8, entry)
    data_segment = pack("<II16sQQQQIIII", 0x19, 152, b"__DATA", 16384, 16384,
                        16384, 16384, 3, 3, 1, 0)
    info = pack("<16s16sQQ8I", b"__all_image_info", b"__DATA", 16416, 256,
                16416, 3, 0, 0, 0, 0, 0, 0)
    pack_into("<I", image, 16416, 17)
    commands = text_segment + section + thread + data_segment + info
    pack_into("<8I", image, 0, 0xfeedfacf, 0x0100000c, 0, 7, 3, len(commands), 1, 0)
    image[32:32 + len(commands)] = commands
    image[entry:entry + len(text)] = text
    (BUILD / "linker-probe").write_bytes(image)


if __name__ == "__main__":
    main()
