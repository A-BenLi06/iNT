// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "static_trust.hpp"

namespace iuwp::codesign {
// Type and magic are defined in XNU osfmk/kern/cs_blobs.h. A special slot
// hash covers the complete child blob, including magic and length.
enum class SpecialSlot : uint32_t {
    requirements = 2, derEntitlements = 7, launchSelf = 8, launchParent = 9,
    launchResponsible = 10, libraryConstraint = 11
};

inline std::optional<Bytes> verifiedSpecialBlob(const VerifiedCodeDirectory& code, SpecialSlot slot) {
    constexpr size_t digestBytes = 32;
    const auto type = uint32_t(slot);
    auto blob = code.superblob;
    auto directory = code.directory;
    auto count = be32(blob.data() + 8);
    const auto hashes = be32(directory.data() + 16);
    const auto special = be32(directory.data() + 24);
    auto magic = slot == SpecialSlot::requirements ? 0xfade0c01u :
        slot == SpecialSlot::derEntitlements ? 0xfade7172u : 0xfade8181u;

    // These directory/table bounds were already established by signedRange.
    // A duplicate requested slot is ambiguous even if one digest matches.
    Bytes child;
    for (uint32_t i = 0; i < count; ++i) {
        auto entry = blob.data() + 12 + i * 8;
        if (be32(entry) != type) continue;
        auto start = be32(entry + 4);
        if (!child.empty() || be32(blob.data() + start) != magic) return {};
        child = blob.subspan(start, be32(blob.data() + start + 4));
    }

    if (type > special)
        return child.empty() ? std::optional<Bytes>(Bytes{}) : std::nullopt;
    auto expected = directory.subspan(hashes - size_t(type) * digestBytes, digestBytes);
    if (child.empty())
        return std::ranges::all_of(expected, [](uint8_t b) { return b == 0; }) ?
            std::optional<Bytes>(Bytes{}) : std::nullopt;
    std::array<uint8_t, digestBytes> actual{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(child.data()),
                   ULONG(child.size()), actual.data(), ULONG(actual.size())) < 0 ||
        std::memcmp(actual.data(), expected.data(), digestBytes)) return {};
    if (child.size() <= 8) return {};
    return child;
}

inline std::optional<Bytes> verifiedSpecialSlot(const VerifiedCodeDirectory& code, SpecialSlot slot) {
    auto blob = verifiedSpecialBlob(code, slot);
    if (!blob || blob->empty()) return blob;
    return blob->subspan(8);
}

inline std::optional<Bytes> coreEntitlementsDictionary(Bytes input) {
    auto wrapper = derField(input, 0x70);
    if (!wrapper || !input.empty()) return {};
    auto version = derField(*wrapper, 0x02);
    if (!version || version->size() != 1 || (*version)[0] != 1) return {};
    auto dictionary = derField(*wrapper, 0xb0);
    if (!dictionary || !wrapper->empty()) return {};
    return dictionary;
}

inline bool derKeyIs(Bytes key, std::string_view name) {
    return key.size() == name.size() && std::memcmp(key.data(), name.data(), name.size()) == 0;
}

inline bool verifiedBooleanEntitlement(const VerifiedCodeDirectory& code, std::string_view name) {
    auto slot = verifiedSpecialSlot(code, SpecialSlot::derEntitlements);
    if (!slot || slot->empty()) return false;
    auto dictionary = coreEntitlementsDictionary(*slot);
    if (!dictionary) return false;
    std::optional<bool> value;
    while (!dictionary->empty()) {
        auto pair = derField(*dictionary, 0x30);
        if (!pair) return false;
        auto key = derField(*pair, 0x0c);
        auto entry = derValue(*pair);
        if (!key || !entry || !pair->empty()) return false;
        if (!derKeyIs(*key, name)) continue;
        if (value || entry->tag != 1 || entry->bytes.size() != 1 ||
            (entry->bytes[0] != 0 && entry->bytes[0] != 0xff)) return false;
        value = entry->bytes[0] != 0;
    }
    return value.value_or(false);
}

inline std::optional<Bytes> constraintField(Bytes& entries, std::string_view name, uint8_t tag) {
    auto pair = derField(entries, 0x30);
    if (!pair) return {};
    auto key = derField(*pair, 0x0c);
    if (!key || !derKeyIs(*key, name)) return {};
    auto value = derField(*pair, tag);
    if (!value || !pair->empty()) return {};
    return value;
}

inline bool constraintByte(Bytes& entries, std::string_view name, uint8_t tag, uint8_t expected) {
    auto value = constraintField(entries, name, tag);
    return value && value->size() == 1 && value->front() == expected;
}

// LWCR v1. Consume the entire dictionary so extra facts, duplicate keys,
// or a different constraint language version remain unsupported.
inline bool requiresKernelParent(Bytes input) {
    auto dictionary = coreEntitlementsDictionary(input);
    if (!dictionary || !constraintByte(*dictionary, "ccat", 0x02, 0) ||
        !constraintByte(*dictionary, "comp", 0x02, 1)) return false;
    auto requirements = constraintField(*dictionary, "reqs", 0xb0);
    return requirements && constraintByte(*requirements, "is-kernel-proc", 0x01, 0xff) &&
        requirements->empty() && constraintByte(*dictionary, "vers", 0x02, 1) && dictionary->empty();
}

inline bool requiresSystemServiceFromInit(Bytes input) {
    auto dictionary = coreEntitlementsDictionary(input);
    return dictionary && constraintByte(*dictionary, "ccat", 0x02, 1) &&
        constraintByte(*dictionary, "comp", 0x02, 1) &&
        constraintByte(*dictionary, "vers", 0x02, 1) && dictionary->empty();
}

inline constexpr std::string_view panicCrashEntitlement = "com.apple.private.spawn-panic-crash-behavior";
}
