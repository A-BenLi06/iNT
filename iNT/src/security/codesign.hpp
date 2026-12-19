// SPDX-License-Identifier: GPL-3.0-or-later
// Embedded SuperBlob layout adapted from iDroid kernel/codesign_parse.h.
#pragma once
#include "../loader/image.hpp"
#include <map>
#include <optional>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

namespace iuwp {
namespace codesign {
inline uint32_t be32(const uint8_t* p) {
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}

inline std::optional<a64::linkedit_data_command> signature(Bytes image) {
    using namespace idroid::macho;
    if (image.size() < kHeaderSize) return {};
    auto h = parse_header(image.data());
    if (h.magic != kMagic64 || h.cputype != kCpuTypeArm64 ||
        (h.cpusubtype & ioswine::CPU_SUBTYPE_MASK) > ioswine::CPU_SUBTYPE_ARM64E ||
        !commands_in_file(h.sizeofcmds, image.size())) return {};
    const auto* cmds = image.data() + kHeaderSize;
    std::optional<a64::linkedit_data_command> sig;
    uint32_t pos = 0;
    for (uint32_t i = 0; i < h.ncmds; ++i) {
        uint32_t type;
        auto size = command_at(cmds, h.sizeofcmds, pos, &type);
        if (!size || size % 8) return {};
        if (type == 0x1d) { // LC_CODE_SIGNATURE
            if (sig || size != sizeof(a64::linkedit_data_command)) return {};
            sig = field<a64::linkedit_data_command>(cmds + pos);
            if (!commands_in_file(h.sizeofcmds, sig->dataoff) || sig->dataoff > image.size() ||
                sig->datasize < 12 || sig->datasize > (64u << 20) ||
                sig->datasize > image.size() - sig->dataoff) return {};
        }
        pos += size;
    }
    if (pos != h.sizeofcmds) return {};
    return sig;
}

// Child offsets are relative to the SuperBlob and cannot include padding
// reserved by the linker at the end of LC_CODE_SIGNATURE.
inline Bytes directory(Bytes blob) {
    const auto* base = blob.data();
    if (blob.size() < 12 || be32(base) != 0xfade0cc0) return {};
    auto length = be32(base + 4), count = be32(base + 8);
    if (length < 12 || length > blob.size() || count > (length - 12) / 8 || count > 4096) return {};
    std::map<uint32_t, uint32_t> ranges;
    std::array<bool, 6> seen{}; // primary and CSSLOT_ALTERNATE_CODEDIRECTORIES
    Bytes selected;
    for (uint32_t i = 0; i < count; ++i) {
        auto type = be32(base + 12 + i * 8), start = be32(base + 16 + i * 8);
        if (start < 12 + 8 * count || start > length - 8) return {};
        auto size = be32(base + start + 4);
        if (size < 8 || size > length - start) return {};
        auto next = ranges.lower_bound(start);
        if ((next != ranges.end() && next->first < start + size) ||
            (next != ranges.begin() && std::prev(next)->second > start)) return {};
        ranges.emplace_hint(next, start, start + size);
        if (type && (type < 0x1000 || type >= 0x1005)) continue;
        auto slot = type ? type - 0x1000 + 1 : 0;
        if (seen[slot] || size < 44 || be32(base + start) != 0xfade0c02) return {};
        seen[slot] = true;
        if (base[start + 37] == 2) { // CS_HASHTYPE_SHA256
            if (!selected.empty()) return {};
            selected = blob.subspan(start, size);
        }
    }
    return seen[0] ? selected : Bytes{};
}

// Embedded and detached signatures share the same page table. The caller
// supplies exactly the bytes that must be covered, including the last page.
inline std::optional<uint64_t> verifiedPages(Bytes image, Bytes cd) {
    if (cd.size() < 44 || be32(cd.data()) != 0xfade0c02 || be32(cd.data() + 4) != cd.size()) return {};
    const auto* p = cd.data();
    auto version = be32(p + 8), hashes = be32(p + 16), special = be32(p + 24);
    auto slots = be32(p + 28), limit = be32(p + 32);
    // CS_CodeDirectory grows by appending fields before its variable data.
    constexpr uint32_t sizes[] = {44, 48, 52, 64, 88, 96, 108};
    if (version < 0x20000 || version >= 0x20700) return {};
    auto header = sizes[(version - 0x20000) >> 8];
    if (cd.size() < header || (version >= 0x20100 && be32(p + 44)) ||
        (version >= 0x20300 && (be32(p + 56) || be32(p + 60)))) return {};
    constexpr uint32_t digestSize = 32;
    if (p[36] != digestSize || p[37] != 2 || (p[39] != 12 && p[39] != 14) || limit != image.size() ||
        hashes < header || hashes > cd.size() || special > (hashes - header) / digestSize ||
        slots > (cd.size() - hashes) / digestSize) return {};
    auto firstHash = hashes - special * digestSize;
    auto stringInDirectory = [&](uint32_t offset) {
        return offset >= header && offset < firstHash && std::memchr(p + offset, 0, firstHash - offset);
    };
    if (!stringInDirectory(be32(p + 20)) ||
        (version >= 0x20200 && be32(p + 48) && !stringInDirectory(be32(p + 48)))) return {};
    auto page = 1u << p[39];
    if (slots != (uint64_t(limit) + page - 1) / page) return {};
    for (uint32_t i = 0; i < slots; ++i) {
        auto offset = i * page;
        uint8_t digest[digestSize];
        if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(image.data() + offset),
                       std::min(page, limit - offset), digest, sizeof digest) < 0 ||
            std::memcmp(digest, p + hashes + i * digestSize, digestSize)) return {};
    }
    return limit;
}
} // namespace codesign

// Checks integrity of the covered file bytes only. A CodeDirectory does not
// establish who signed an image or grant any entitlement to the process.
inline std::optional<uint64_t> signedRange(Bytes image, uint64_t blobOffset, uint64_t blobSize) {
    auto sig = codesign::signature(image);
    if (!sig || sig->dataoff != blobOffset || sig->datasize != blobSize) return {};
    auto cd = codesign::directory(image.subspan(sig->dataoff, sig->datasize));
    return codesign::verifiedPages(image.first(sig->dataoff), cd);
}
} // namespace iuwp
