// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "codesign.hpp"

namespace iuwp::codesign {
using CdHash = std::array<uint8_t, 20>;

struct DerValue {
    uint8_t tag;
    Bytes bytes;
};

inline std::optional<DerValue> derValue(Bytes& input) {
    if (input.size() < 2 || (input[0] & 0x1f) == 0x1f) return {};
    const auto tag = input[0];
    auto length = size_t(input[1]);
    input = input.subspan(2);
    if (length & 0x80) {
        const auto lengthBytes = length & 0x7f;
        if (!lengthBytes || lengthBytes > 4 || lengthBytes > input.size() || !input.front()) return {};
        length = 0;
        for (auto byte : input.first(lengthBytes)) length = (length << 8) | byte;
        if (length < 128) return {};
        input = input.subspan(lengthBytes);
    }
    if (length > input.size()) return {};
    auto value = input.first(length);
    input = input.subspan(length);
    return DerValue{tag, value};
}

inline std::optional<Bytes> derField(Bytes& input, uint8_t expected) {
    auto value = derValue(input);
    if (!value || value->tag != expected) return {};
    return value->bytes;
}

struct StaticTrustEntry {
    uint8_t hashType, flags, constraintCategory;
};

class StaticTrustIndex {
    static constexpr size_t headerBytes = 24, entryBytes = 24;
    Bytes entries;

    explicit StaticTrustIndex(Bytes items) : entries(items) {}

    static bool identifier(Bytes& input, std::string_view expected) {
        auto value = derField(input, 0x16); // IA5String
        return value && value->size() == expected.size() &&
            std::memcmp(value->data(), expected.data(), expected.size()) == 0;
    }

    static uint32_t little32(const uint8_t* p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    }

public:
    static std::optional<StaticTrustIndex> parse(Bytes input) {
        auto sequence = derField(input, 0x30);
        if (!sequence || !input.empty() || !identifier(*sequence, "IM4P") ||
            !identifier(*sequence, "trst") || !derField(*sequence, 0x16)) return {};
        auto payload = derField(*sequence, 0x04);
        if (!payload || !sequence->empty() || payload->size() < headerBytes ||
            little32(payload->data()) != 2) return {};
        auto entries = payload->subspan(headerBytes);
        const auto count = little32(payload->data() + 20);
        if (entries.size() % entryBytes || count != entries.size() / entryBytes) return {};
        for (size_t offset = 0; offset < entries.size(); offset += entryBytes) {
            auto entry = entries.subspan(offset, entryBytes);
            if (entry.back() || (offset && std::memcmp(entry.data() - entryBytes, entry.data(), CdHash{}.size()) >= 0))
                return {};
        }
        return StaticTrustIndex(entries);
    }

    size_t size() const { return entries.size() / entryBytes; }

    std::optional<StaticTrustEntry> find(const CdHash& hash) const {
        size_t low = 0, high = size();
        while (low < high) {
            auto middle = low + (high - low) / 2;
            auto entry = entries.subspan(middle * entryBytes, entryBytes);
            auto order = std::memcmp(hash.data(), entry.data(), hash.size());
            if (order > 0) low = middle + 1;
            else if (order < 0) high = middle;
            else return StaticTrustEntry{entry[20], entry[21], entry[22]};
        }
        return {};
    }
};

struct VerifiedCodeDirectory {
    CdHash hash;
    uint64_t bytes;
    uint32_t flags;
    std::string identifier;
    // Both ranges refer to the same image whose code pages were verified.
    Bytes superblob, directory;
};

inline std::optional<VerifiedCodeDirectory> verifiedCodeDirectory(Bytes image) {
    auto sig = signature(image);
    if (!sig) return {};
    auto verified = signedRange(image, sig->dataoff, sig->datasize);
    if (!verified) return {};
    auto superblob = image.subspan(sig->dataoff, sig->datasize);
    auto cd = directory(superblob);
    std::array<uint8_t, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(cd.data()),
                   ULONG(cd.size()), digest.data(), ULONG(digest.size())) < 0) return {};
    auto id = reinterpret_cast<const char*>(cd.data() + be32(cd.data() + 20));
    VerifiedCodeDirectory result{{}, *verified, be32(cd.data() + 12), id, superblob, cd};
    std::copy_n(digest.begin(), result.hash.size(), result.hash.begin());
    return result;
}
}
