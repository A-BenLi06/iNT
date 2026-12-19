// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from loader/macho.c apply_bind_opcodes and apply_rebase_opcodes
// on 2026-12-15. Decode into checked file offsets instead of host pointers.
#pragma once
#include <span>
#include <string_view>
#include <stdexcept>

namespace ioswine {
using Stream = std::span<const uint8_t>;

inline uint8_t byte(Stream& data) {
    if (data.empty()) throw std::runtime_error("truncated dyld stream");
    auto b = data.front();
    data = data.subspan(1);
    return b;
}

inline uint64_t leb(Stream& data, bool sign = false) {
    uint64_t value = 0;
    for (unsigned shift = 0; shift < 64; shift += 7) {
        auto b = byte(data);
        if (shift == 63 && b != 0 && b != (sign ? 127 : 1))
            throw std::runtime_error("dyld LEB overflow");
        value |= uint64_t(b & 0x7f) << shift;
        if (!(b & 0x80)) {
            if (sign && (b & 0x40) && shift < 57) value |= UINT64_MAX << (shift + 7);
            return value;
        }
    }
    throw std::runtime_error("invalid dyld LEB");
}

inline std::string_view symbol(Stream& data) {
    if (data.empty()) throw std::runtime_error("missing dyld symbol");
    auto end = static_cast<const uint8_t*>(std::memchr(data.data(), 0, data.size()));
    if (!end || end == data.data()) throw std::runtime_error("invalid dyld symbol");
    std::string_view result(reinterpret_cast<const char*>(data.data()), end - data.data());
    data = data.subspan(result.size() + 1);
    return result;
}

enum class Action { rebase, bind, lazy };

template<class Fix>
void apply(Stream data, Action action, Fix fix) {
    uint64_t offset = 0, addend = 0;
    int segment = -1, ordinal = 0;
    bool weak = false;
    std::string_view name;
    auto advance = [&](uint64_t amount) {
        if (amount > UINT64_MAX - offset) throw std::runtime_error("dyld offset overflow");
        offset += amount;
    };
    while (!data.empty()) {
        uint8_t b = byte(data);
        uint8_t op = b & 0xf0, imm = b & 15;
        if (op == 0) {
            if (action != Action::lazy) return;
            segment = -1; ordinal = 0; name = {}; addend = 0; weak = false;
            continue;
        }
        uint64_t n = 1, skip = 0;
        if (action == Action::rebase) {
            switch (op) {
            case 0x10: if (imm != 1) throw std::runtime_error("unsupported rebase type"); continue;
            case 0x20: segment = imm; offset = leb(data); continue;
            case 0x30: advance(leb(data)); continue;
            case 0x40: advance(imm * 8); continue;
            case 0x50: n = imm; break;
            case 0x60: n = leb(data); break;
            case 0x70: skip = leb(data); break;
            case 0x80: n = leb(data); skip = leb(data); break;
            default: throw std::runtime_error("unsupported rebase opcode");
            }
        } else {
            switch (op) {
            case 0x10: ordinal = imm; continue;
            case 0x20: {
                auto ord = leb(data);
                if (ord > INT32_MAX) throw std::runtime_error("invalid dylib ordinal");
                ordinal = int(ord); continue;
            }
            case 0x30: ordinal = imm ? int(imm) - 16 : 0; continue;
            case 0x40: name = symbol(data); weak = imm & 1; continue;
            case 0x50: if (imm != 1) throw std::runtime_error("unsupported bind type"); continue;
            case 0x60: addend = leb(data, true); continue;
            case 0x70: segment = imm; offset = leb(data); continue;
            case 0x80: advance(leb(data)); continue;
            case 0x90: break;
            case 0xa0: skip = leb(data); break;
            case 0xb0: skip = imm * 8; break;
            case 0xc0: n = leb(data); skip = leb(data); break;
            default: throw std::runtime_error("unsupported bind opcode");
            }
            if (name.empty()) throw std::runtime_error("bind without symbol");
        }
        while (n--) {
            fix(segment, offset, ordinal, name, weak, addend);
            advance(8);
            advance(skip);
        }
    }
}
} // namespace ioswine
