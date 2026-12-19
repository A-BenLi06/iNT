"""Translate the three profiled blocks of the 24C69 libobjcMsgSend lookup loop."""

import hashlib
import struct

ENTRY = 0x18800083C
BLOCKS = (ENTRY, ENTRY + 24, ENTRY + 28)
CODE_HASH = "bbd60b170968be21133072a96fa9180472983fef101c94926e82ff8408b33fa3"


def read_blocks(subcache):
    # dyld_cache_mapping_and_slide_info, see third_party/ioswine/dsc.hpp.
    with subcache.open("rb") as f:
        header = f.read(512)
        uuid = header[0x58:0x68].hex()
        if uuid != "d3a4ef977c6e3271a352751db627153a":
            raise ValueError("expected the 24C69 arm64e .01 subcache")
        offset, count = struct.unpack_from("<II", header, 0x138)
        f.seek(offset)
        for _ in range(min(count, 512)):
            base, size, pos, _, _, _, _, prot = struct.unpack("<6QII", f.read(56))
            if prot & 4 and base <= ENTRY and ENTRY + 36 <= base + size:
                f.seek(pos + ENTRY - base)
                code = f.read(12)
                f.seek(12, 1)  # Stop at the hit exit. No indirect call translation.
                code += f.read(12)
                if hashlib.sha256(code).hexdigest() != CODE_HASH:
                    raise ValueError("unexpected lookup loop bytes")
                return uuid, code
    raise ValueError("no executable mapping covering lookup loop")


PREAMBLE = """#include "state.h"
int _DllMainCRTStartup(void *module, unsigned reason, void *reserved) {
    return 1;
}

static uint32_t cmp(uint64_t a, uint64_t b) {
    uint64_t r = a - b;
    uint32_t n = r >> 63, z = r == 0, c = a >= b, v = ((a ^ b) & (a ^ r)) >> 63;
    return (n << 31) | (z << 30) | (c << 29) | (v << 28);
}
"""


def label(pc):
    return f"b_{pc:x}"


def lower(pc, words, fused):
    # Accept only the pinned LDP/CMP/B.NE, CBZ, CMP/B.HS sequence. Generate
    # exactly the same checks and register operations for both CFG layouts.
    def edge(target):
        if fused and target in BLOCKS:
            return f"goto {label(target)};"
        return f"s->pc = {target:#x}ULL; " + ("goto leave;" if fused else "return 1;")

    stop = f"s->pc = {pc:#x}ULL; goto leave;" if fused else "return 0;"
    lines = [f"if (!s->blocks || s->instructions < {len(words)}) {{ {stop} }}"]
    for i, word in enumerate(words):
        rd, rn, rm = word & 31, (word >> 5) & 31, (word >> 16) & 31
        if word & 0xffc00000 == 0xa8c00000:  # LDP post-index
            rt2 = (word >> 10) & 31
            delta = ((((word >> 15) & 127) ^ 64) - 64) * 8
            lines += [
                f"uint64_t index = s->x[{rn}] - TABLE_BASE;",
                f"if ((index & 15) || index / 16 >= TABLE_COUNT) {{ {stop} }}",
                f"s->x[{rd}] = table[index / 16].value;",
                f"s->x[{rt2}] = table[index / 16].key;",
                f"s->x[{rn}] += {delta};",
            ]
        elif word & 0xffe0fc1f == 0xeb00001f:  # CMP Xn, Xm
            if fused:
                lines.append(f"dirty = 1; a = s->x[{rn}]; b = s->x[{rm}];")
            else:
                lines.append(f"s->nzcv = cmp(s->x[{rn}], s->x[{rm}]);")
        else:
            if word & 0xff000000 == 0xb4000000:
                condition = f"!s->x[{rd}]"
            elif word & 0xff000010 == 0x54000000:
                conditions = ({1: "a != b", 2: "a >= b"} if fused else
                              {1: "!(s->nzcv & (1u << 30))", 2: "s->nzcv & (1u << 29)"})
                condition = conditions[word & 15]
            else:
                raise ValueError("unsupported instruction")
            disp = ((word >> 5) & 0x7ffff)  # signed imm19 in instruction units
            target = pc + 4 * (i + ((disp ^ 0x40000) - 0x40000))
            lines += [
                f"--s->blocks; s->instructions -= {len(words)};",
                f"if ({condition}) {{ {edge(target)} }}",
                edge(pc + 4 * (i + 1)),
            ]
    return "\n    ".join(lines)


def translate(code):
    if hashlib.sha256(code).hexdigest() != CODE_HASH:
        raise ValueError("unsupported region")
    words = struct.unpack("<6I", code)
    blocks = dict(zip(BLOCKS, [words[:3], words[3:4], words[4:]], strict=True))
    args = "(State *restrict s, const Bucket *restrict table)"
    output = [PREAMBLE]
    for pc, ops in blocks.items():
        output.append(f"static __attribute__((noinline)) int {label(pc)}{args} {{\n"
                      f"    {lower(pc, ops, False)}\n}}")
    output.append(f"__declspec(dllexport) void separate{args} {{\n    for (;;) switch (s->pc) {{")
    for pc in blocks:
        output.append(f"    case {pc:#x}ULL: if (!{label(pc)}(s, table)) return; break;")
    output.append("    default: return;\n    }\n}")
    # Only materialize NZCV on exits, including budget stops and memory fallback.
    output.append(f"__declspec(dllexport) void region{args} {{\n"
                  "    uint64_t a = 0, b = 0; int dirty = 0;\n    switch (s->pc) {")
    for pc in blocks:
        output.append(f"    case {pc:#x}ULL: goto {label(pc)};")
    output.append("    default: return;\n    }")
    for pc, ops in blocks.items():
        output.append(f"{label(pc)}: {{\n    {lower(pc, ops, True)}\n}}")
    output.append("leave:\n    if (dirty) s->nzcv = cmp(a, b);\n}")
    return "\n".join(output)
