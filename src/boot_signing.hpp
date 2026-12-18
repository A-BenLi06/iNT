// SPDX-License-Identifier: GPL-3.0-or-later
// System Mode identity policy based on the checked firmware path in 87d310d.
#pragma once

#include "link.hpp"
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

    HANDLE handle() const { return mapping.get(); }
    size_t size() const { return length; }

    std::optional<StaticTrustEntry> member(const CdHash& cdhash) const {
        auto entry = index.find(cdhash);
        return entry && entry->hashType == 2 ? entry : std::nullopt;
    }
};

inline constexpr uint32_t bootStatusValid = 0x1, bootStatusAdHoc = 0x2,
    bootStatusPlatform = 0x04000000, bootStatusSigned = 0x20000000;

enum class EmbeddedLaunchPolicy { none, kernelParent, unsupported };

struct BootSigning {
    Mounts::Signing identity;
    EmbeddedLaunchPolicy embedded = EmbeddedLaunchPolicy::none;
    bool hasImplicitConstraint = false;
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
    const bool implicit = entry && entry->constraintCategory;
    for (auto slot : {SpecialSlot::launchSelf, SpecialSlot::launchResponsible, SpecialSlot::libraryConstraint}) {
        auto policy = verifiedSpecialSlot(*code, slot);
        if (!policy || !policy->empty()) return {std::move(identity), EmbeddedLaunchPolicy::unsupported, implicit};
    }
    auto parent = verifiedSpecialSlot(*code, SpecialSlot::launchParent);
    if (!parent || (!parent->empty() && !requiresKernelParent(*parent)))
        return {std::move(identity), EmbeddedLaunchPolicy::unsupported, implicit};
    return {std::move(identity), parent->empty() ? EmbeddedLaunchPolicy::none : EmbeddedLaunchPolicy::kernelParent,
            implicit};
}
}
