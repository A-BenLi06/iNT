// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Derived from loader/macho.c macho_chained_fixup and fixup_chain, 2026-12-15.
// Decode in bounded buffers and use guest virtual addresses for PAC.
#pragma once
#include "fixups.hpp"
#include "pac.hpp"
#include <vector>

namespace ioswine {
inline Stream checked(Stream bytes, size_t pos, size_t n) {
    if (pos > bytes.size() || n > bytes.size() - pos)
        throw std::runtime_error("truncated chained fixups");
    return bytes.subspan(pos, n);
}

template<class T>
T load(Stream bytes, size_t offset) {
    T value;
    std::memcpy(&value, checked(bytes, offset, sizeof value).data(), sizeof value);
    return value;
}

template<class Resolve>
std::vector<uint64_t> imports(Stream blob, Resolve resolve) {
    const auto count = load<uint32_t>(blob, 16);
    if (!count) return {};
    auto format = load<uint32_t>(blob, 20);
    if (format < 1 || format > 3 || count > 1000000)
        throw std::runtime_error("unsupported chained import format or count");
    size_t stride = format == 1 ? 4 : format == 2 ? 8 : 16;
    auto table = checked(blob, load<uint32_t>(blob, 8), count * stride);
    size_t symbols = load<uint32_t>(blob, 12);
    std::vector<uint64_t> result;
    result.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        auto item = table.subspan(i * stride, stride);
        uint32_t raw = load<uint32_t>(item, 0);
        int ordinal;
        bool weak;
        uint32_t nameOffset;
        uint64_t addend = 0;
        if (format == 3) {
            ordinal = raw & 0xffff;
            if (ordinal > 0xfff0) ordinal -= 0x10000;
            weak = (raw >> 16) & 1;
            nameOffset = load<uint32_t>(item, 4);
            addend = load<uint64_t>(item, 8);
        } else {
            ordinal = raw & 0xff;
            if (ordinal > 0xf0) ordinal -= 0x100;
            weak = (raw >> 8) & 1;
            nameOffset = raw >> 9;
            if (format == 2) addend = load<int32_t>(item, 4);
        }
        if (symbols + nameOffset >= blob.size()) throw std::runtime_error("bad chained symbol");
        auto text = blob.subspan(symbols + nameOffset);
        auto address = resolve(ordinal, symbol(text), weak);
        result.push_back(address ? address + addend : 0);
    }
    return result;
}

template<class Sign>
void chain(std::span<uint8_t> page, size_t pos, uint16_t format, uint64_t pageAddress,
           uint64_t base, uint64_t slide, const std::vector<uint64_t>& symbols,
           size_t& budget, Sign sign) {
    for (;;) {
        if (!budget || pos > page.size() || page.size() - pos < 8)
            throw std::runtime_error("chained fixup exceeds page or budget");
        --budget;
        auto raw = load<uint64_t>(page, pos);
        uint64_t value;
        size_t next;
        if (format == 1 || format == 9 || format == 12) {
            const bool auth = raw >> 63, bind = (raw >> 62) & 1;
            next = ((raw >> 51) & 0x7ff) * 8;
            if (bind) {
                auto index = raw & (format == 12 ? 0xffffff : 0xffff);
                if (index >= symbols.size()) throw std::runtime_error("bad chained import index");
                value = symbols[index];
                if (value && !auth) value += int64_t(raw << 13) >> 45;
            } else if (auth) {
                value = base + uint32_t(raw);
            } else {
                value = (raw & 0x7ffffffffffull) + (format == 1 ? slide : base);
                value |= ((raw >> 43) & 0xff) << 56;
            }
            if (auth && value) {
                auto slot = pageAddress + pos;
                auto disc = discriminator(slot, uint16_t(raw >> 32), (raw >> 48) & 1);
                value = sign(slot, value, unsigned((raw >> 49) & 3), disc);
            }
        } else if (raw >> 63) {
            next = ((raw >> 51) & 0xfff) * 4;
            auto index = raw & 0xffffff;
            if (index >= symbols.size()) throw std::runtime_error("bad chained import index");
            value = symbols[index];
            if (value) value += (raw >> 24) & 0xff;
        } else {
            next = ((raw >> 51) & 0xfff) * 4;
            value = (raw & 0xfffffffffull) + (format == 2 ? slide : base);
            value |= ((raw >> 36) & 0xff) << 56;
        }
        std::memcpy(page.data() + pos, &value, sizeof value);
        if (!next) return;
        if (next < 8) throw std::runtime_error("overlapping chained fixup");
        pos += next;
    }
}

template<class Segments, class Resolve, class Sign>
void chained(Stream blob, std::span<uint8_t> file, const Segments& segments, uint64_t base,
             uint64_t slide, size_t& budget, Resolve resolve, Sign sign) {
    if (load<uint32_t>(blob, 0) || load<uint32_t>(blob, 24))
        throw std::runtime_error("unsupported chained fixup version");
    auto symbols = imports(blob, resolve);
    auto offset = load<uint32_t>(blob, 4);
    if (offset < 28 || offset >= blob.size()) throw std::runtime_error("bad chain starts");
    auto starts = blob.subspan(offset);
    auto count = load<uint32_t>(starts, 0);
    if (count > segments.size()) throw std::runtime_error("bad chain segment count");
    for (size_t i = 0; i < count; ++i) {
        auto at = load<uint32_t>(starts, 4 + i * 4);
        if (!at) continue;
        auto header = checked(starts, at, load<uint32_t>(starts, at));
        const auto& seg = segments[i];
        auto pageSize = load<uint16_t>(header, 4);
        auto format = load<uint16_t>(header, 6);
        auto pages = load<uint16_t>(header, 20);
        if (!(seg.protection & 2) || seg.base < base || seg.base - base != load<uint64_t>(header, 8) ||
            (pageSize != 4096 && pageSize != 16384) ||
            (format != 2 && format != 6 && format != 1 && format != 9 && format != 12))
            throw std::runtime_error("unsupported chained pointer format or segment");
        for (size_t page = 0; page < pages; ++page) {
            auto start = load<uint16_t>(header, 22 + page * 2);
            if (start == 0xffff) continue;
            size_t pg = page * pageSize;
            if (pg >= seg.bytes || start >= pageSize)
                throw std::runtime_error("invalid chain page start");
            auto size = std::min<size_t>(pageSize, seg.bytes - pg);
            auto data = file.subspan(seg.offset + pg, size);
            chain(data, start, format, seg.base + pg, base, slide, symbols, budget, sign);
        }
    }
}
} // namespace ioswine
