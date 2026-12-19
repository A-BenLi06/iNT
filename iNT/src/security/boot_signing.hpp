// SPDX-License-Identifier: GPL-3.0-or-later
// System Mode identity policy based on the checked firmware path in 87d310d.
#pragma once

#include "../runtime/mounts.hpp"
#include "../loader/link.hpp"
#include "boot_policy.hpp"

namespace iuwp::codesign {
class BootTrust {
    const std::shared_ptr<void> mapping, view;
    const size_t length;
    const StaticTrustIndex index;
    static constexpr size_t maxBytes = 16 << 20;

    BootTrust(std::shared_ptr<void> handle, std::shared_ptr<void> mapped, size_t size, StaticTrustIndex parsed)
        : mapping(std::move(handle)), view(std::move(mapped)), length(size), index(parsed) {}

public:
    static std::shared_ptr<const BootTrust> adopt(HANDLE handle, size_t length) {
        if (!handle || handle == INVALID_HANDLE_VALUE) throw std::runtime_error("invalid static trust cache mapping");
        std::shared_ptr<void> mapping(handle, CloseHandle);
        if (length < 24 || length > maxBytes) throw std::runtime_error("invalid static trust cache size");
        auto raw = MapViewOfFile(handle, FILE_MAP_READ, 0, 0, length);
        if (!raw) throw std::runtime_error("cannot map static trust cache");
        std::shared_ptr<void> view(raw, UnmapViewOfFile);
        auto cache = StaticTrustIndex::parse({static_cast<const uint8_t*>(view.get()), length});
        if (!cache) throw std::runtime_error("invalid static trust cache");
        return std::shared_ptr<const BootTrust>(new BootTrust(std::move(mapping), std::move(view), length, *cache));
    }

    static std::shared_ptr<const BootTrust> open(const fs::path& root) {
        auto path = root / "StaticTrustCache";
        if (!fs::exists(path)) return {};
        inbox::Entry input;
        LARGE_INTEGER length{};
        if (!openMountedImage(path, input) || !GetFileSizeEx(input.handle, &length) ||
            length.QuadPart < 24 || uint64_t(length.QuadPart) > maxBytes)
            throw std::runtime_error("invalid static trust cache");
        return adopt(CreateFileMappingW(input.handle, nullptr, PAGE_READONLY, 0, 0, nullptr), size_t(length.QuadPart));
    }

    bool matchesSystemLaunchProfile() const {
        // SHA-384 of StaticTrustCache in the iPhone14,7 d27ap 24C69 Erase
        // Install build manifest. AMFI from that build supplies these rules.
        constexpr std::array<uint8_t, 48> expected = {
            0xec, 0xcc, 0x7c, 0x0c, 0xc6, 0x27, 0x81, 0x50, 0x38, 0xc1, 0x0c, 0x09,
            0x5e, 0x14, 0x1e, 0xfc, 0x63, 0x8e, 0x53, 0xa2, 0xf7, 0xd4, 0x7c, 0xb7,
            0x9a, 0x7b, 0xd7, 0x65, 0x7b, 0x47, 0x6d, 0xb0, 0x04, 0xae, 0x6f, 0xcb,
            0x0a, 0xd4, 0xef, 0x95, 0xc9, 0x13, 0x67, 0xf1, 0xcd, 0x55, 0xcd, 0xc1,
        };
        std::array<uint8_t, expected.size()> digest{};
        return BCryptHash(BCRYPT_SHA384_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(view.get()),
                          ULONG(length), digest.data(), ULONG(digest.size())) >= 0 && digest == expected;
    }

    HANDLE handle() const { return mapping.get(); }
    size_t size() const { return length; }

    std::optional<StaticTrustEntry> member(const CdHash& cdhash) const {
        auto entry = index.find(cdhash);
        return entry && entry->hashType == 2 ? entry : std::nullopt;
    }
};

inline constexpr uint32_t bootStatusValid = 0x1, bootStatusAdHoc = 0x2,
    bootStatusPlatform = 0x04000000, bootStatusSigned = 0x20000000;

enum class EmbeddedLaunchPolicy { none, kernelParent, systemServiceFromInit, unsupported };

struct BootSigning {
    Mounts::Signing identity;
    EmbeddedLaunchPolicy embedded = EmbeddedLaunchPolicy::none;
    std::optional<StaticTrustEntry> member;

    bool hasImplicitConstraint() const { return member && member->constraintCategory; }
    bool matchesSystemCategory(uint8_t category) const {
        return member && !member->flags && member->constraintCategory == category;
    }
    bool allowsSystemService(uint32_t parent) const {
        // Code verification and the on-system-volume predicate use the
        // pinned executable on the configured read-only guest root.
        // The caller checks launch type 1, verified init and the firmware
        // profile. Category 1 additionally requires an init parent, unlike
        // categories 3 and 12. All three require platform validation.
        if (!(identity.flags & bootStatusPlatform)) return false;
        // The signed category-1 self constraint narrows the trust-cache
        // category. Both policies must permit this same service launch.
        if (embedded != EmbeddedLaunchPolicy::none &&
            !(embedded == EmbeddedLaunchPolicy::systemServiceFromInit && parent == 1)) return false;
        return (parent == 1 && matchesSystemCategory(1)) ||
            matchesSystemCategory(3) || matchesSystemCategory(12);
    }
};

inline BootSigning bootSigning(const Image& image, Bytes file, const BootTrust* cache = nullptr) {
    auto code = verifiedCodeDirectory(file);
    if (!code) return {};
    for (const auto& segment : image.segments)
        if ((segment.protection & 4) && (segment.offset > code->bytes ||
            segment.bytes > code->bytes - segment.offset)) return {};
    auto flags = bootStatusSigned | (code->flags & bootStatusAdHoc);
    auto entry = cache ? cache->member(code->hash) : std::nullopt;
    if (entry) flags |= bootStatusPlatform | bootStatusValid;
    Mounts::Signing identity{flags, std::move(code->identifier),
        bool(entry) && verifiedBooleanEntitlement(*code, panicCrashEntitlement)};
    identity.serviceProxy = entry && cache->matchesSystemLaunchProfile() &&
        verifiedBooleanEntitlement(*code, "com.apple.private.xpc.is.xpcproxy");
    identity.lowSpaceWritesEntitled = entry &&
        verifiedBooleanEntitlement(*code, "com.apple.private.vfs.allow-low-space-writes");
    if (entry) {
        auto der = verifiedSpecialBlob(*code, SpecialSlot::derEntitlements);
        if (!der) {
            identity.derEntitlementsError = idroid::darwin::EBADEXEC_;
        } else if (der->size() > Mounts::Signing::maxDerEntitlements) {
            identity.derEntitlementsError = idroid::darwin::ENOTSUP_;
        } else {
            identity.derEntitlementsError = 0;
            if (!der->empty()) identity.derEntitlements.assign(der->begin(), der->end());
        }
    }
    for (auto slot : {SpecialSlot::launchResponsible, SpecialSlot::libraryConstraint}) {
        auto policy = verifiedSpecialSlot(*code, slot);
        if (!policy || !policy->empty()) return {std::move(identity), EmbeddedLaunchPolicy::unsupported, entry};
    }
    auto parent = verifiedSpecialSlot(*code, SpecialSlot::launchParent);
    auto self = verifiedSpecialSlot(*code, SpecialSlot::launchSelf);
    if (!parent || !self || (!parent->empty() && !requiresKernelParent(*parent)))
        return {std::move(identity), EmbeddedLaunchPolicy::unsupported, entry};
    if (!self->empty()) {
        const bool understood = parent->empty() && requiresSystemServiceFromInit(*self);
        return {std::move(identity), understood ? EmbeddedLaunchPolicy::systemServiceFromInit :
            EmbeddedLaunchPolicy::unsupported, entry};
    }
    return {std::move(identity), parent->empty() ? EmbeddedLaunchPolicy::none : EmbeddedLaunchPolicy::kernelParent,
            entry};
}
}
