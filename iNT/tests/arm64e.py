"""Build authenticated calls from the same local LLD fixture for both test suites."""
from pathlib import Path
import struct

BUILD = Path(__file__).resolve().parents[1] / "build"
FORMATS = {1: "ARM64E", 9: "ARM64E_USERLAND", 12: "ARM64E_USERLAND24"}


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
