// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "boot_signing.hpp"

namespace iuwp::codesign {
// Ad hoc detached data signatures use an embedded-signature SuperBlob.
// Trust comes from the SHA-256 CodeDirectory in the mounted static cache.
// The identification wrapper carries only a consistency check on the data.
inline std::optional<CdHash> verifiedDetachedSignature(Bytes data, Bytes blob, const BootTrust* cache) {
    if (!cache || data.empty() || data.size() > UINT32_MAX || blob.size() < 12 ||
        blob.size() > (64u << 20) || be32(blob.data() + 4) != blob.size()) return {};
    // F_ADDSIGS also accepts the individual CodeDirectory extracted by
    // the guest from a detached signature. Bind it to the exact file pages.
    bool raw = be32(blob.data()) == 0xfade0c02;
    auto cd = raw ? blob : directory(blob);
    if (cd.size() < 44 || !(be32(cd.data() + 12) & bootStatusAdHoc)) return {};
    std::array<uint8_t, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(cd.data()),
                   ULONG(cd.size()), digest.data(), ULONG(digest.size())) < 0) return {};
    CdHash hash{};
    std::copy_n(digest.begin(), hash.size(), hash.begin());
    if (!cache->member(hash) || !verifiedPages(data, cd)) return {};
    if (raw) return hash;

    // directory() has already checked bounds and disjoint ranges. Only
    // accept the primary CodeDirectory and the supported data-signature slots.
    constexpr uint32_t cms = 0x10000, identification = 0x10001, wrapper = 0xfade0b01;
    const auto count = be32(blob.data() + 8);
    size_t covered = 12 + count * 8;
    bool sawCMS = false, sawId = false;
    for (uint32_t i = 0; i < count; ++i) {
        auto entry = blob.data() + 12 + 8 * i;
        auto type = be32(entry);
        auto child = blob.data() + be32(entry + 4);
        auto length = be32(child + 4);
        covered += length;
        if (!type || type == uint32_t(SpecialSlot::requirements)) continue;
        if (be32(child) != wrapper) return {};
        if (type == cms) {
            if (sawCMS || length != 8) return {};
            sawCMS = true;
        } else if (type == identification) {
            std::array<uint8_t, 20> id{};
            if (sawId || length != 8 + id.size() ||
                BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data.data()),
                           ULONG(data.size()), id.data(), ULONG(id.size())) < 0 ||
                std::memcmp(child + 8, id.data(), id.size())) return {};
            sawId = true;
        } else return {};
    }
    if (covered != blob.size()) return {};
    VerifiedCodeDirectory code{hash, data.size(), be32(cd.data() + 12), {}, blob, cd};
    if (!verifiedSpecialSlot(code, SpecialSlot::requirements)) return {};
    return hash;
}
}
