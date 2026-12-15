// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from loader/dsc.c on 2026-12-15. Work on private page copies
// rather than dereferencing addresses in the Linux host.
#pragma once
#include "pac.hpp"
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>

namespace ioswine::dsc {
constexpr unsigned mappingOffset = 0x10, uuid = 0x58, regionStart = 0xe0,
                   regionSize = 0xe8, trieAddress = 0x108, trieSize = 0x110,
                   mapSlideOffset = 0x138, mapSlideCount = 0x13c,
                   subcacheOffset = 0x188, subcacheCount = 0x18c,
                   imagesOffset = 0x1c0, imagesCount = 0x1c4;

struct MapSlide {
    uint64_t address, size, fileOffset, slideOffset, slideSize, flags;
    uint32_t maxProtection, protection;
};
struct Subcache { uint8_t uuid[16]; uint64_t offset; char suffix[32]; };
struct ImageInfo { uint64_t address, mtime, inode; uint32_t pathOffset, pad; };
struct Slide5 { uint32_t version, pageSize, count, pad; uint64_t valueAdd; };
static_assert(sizeof(MapSlide) == 56 && sizeof(Subcache) == 56 &&
              sizeof(ImageInfo) == 32 && sizeof(Slide5) == 24);

template<class Sign>
void rebase(std::span<uint8_t> page, uint16_t start, uint64_t valueAdd, uint64_t address, Sign sign) {
    if (start == 0xffff) return;
    size_t offset = start;
    for (;;) {
        if (offset + sizeof(uint64_t) > page.size() || offset % 8)
            throw std::runtime_error("invalid dyld cache slide chain");
        uint64_t raw;
        std::memcpy(&raw, page.data() + offset, sizeof raw);
        uint64_t target = raw & 0x3ffffffffull;
        if (target > UINT64_MAX - valueAdd) throw std::runtime_error("dyld cache target overflow");
        uint64_t value = valueAdd + target;
        if (raw >> 63) {
            auto disc = discriminator(address + offset, uint16_t(raw >> 34), (raw >> 50) & 1);
            value = sign(value, (raw >> 51) & 1 ? 2 : 0, disc);
        } else {
            value |= ((raw >> 34) & 0xff) << 56;
        }
        std::memcpy(page.data() + offset, &value, sizeof value);
        auto next = (raw >> 52) & 0x7ff;
        if (!next) return;
        offset += next * 8;
    }
}
} // namespace ioswine::dsc
