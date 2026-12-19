// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../runtime/display.hpp"
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace iuwp {
struct TextureScroll {
    uint32_t first = 0, last = 0, source = 0;
};
using TextureBands = std::array<D2D1_RECT_U, 8>;

inline size_t textureBytes(D2D1_RECT_U r) {
    return size_t(r.right - r.left) * (r.bottom - r.top) * 4;
}

template<size_t Count>
void addTextureDamage(std::array<D2D1_RECT_U, Count>& bands, const uint8_t* before,
                      const uint8_t* after, uint32_t width, uint32_t height, TextureScroll scroll = {},
                      bool refreshVacatedRows = false) {
    size_t pitch = size_t(width) * 4;
    const uint32_t rows = (height + Count - 1) / Count;
    // Merge damage across paints skipped while the application is occluded.
    for (uint32_t y = 0; y < height; ++y, after += pitch) {
        const bool copied = y >= scroll.first && y < scroll.last;
        const uint32_t from = copied ? scroll.source + (y - scroll.first) : y;
        const auto* old = before + from * pitch;
        const bool vacated = refreshVacatedRows && !copied && y >= scroll.source &&
                             y - scroll.source < scroll.last - scroll.first;
        if (!vacated && !std::memcmp(old, after, pitch)) continue;
        auto& rect = bands[y / rows];
        if (!rect.bottom) rect = {width, y, 0, y + 1};
        if (y < rect.top) rect.top = y;
        if (y >= rect.bottom) rect.bottom = y + 1;
        if (vacated) {
            rect.left = 0;
            rect.right = width;
            continue;
        }
        for (uint32_t x = 0; x < rect.left; ++x) {
            if (std::memcmp(old + 4*x, after + 4*x, 4)) {
                rect.left = x;
                break;
            }
        }
        for (uint32_t x = width; x > rect.right; --x) {
            if (std::memcmp(old + 4*(x-1), after + 4*(x-1), 4)) {
                rect.right = x;
                break;
            }
        }
    }
}

inline TextureScroll planTextureScroll(const Frame& previous, const Frame& next,
                                       const TextureBands& direct, TextureBands& damage,
                                       bool refreshVacatedRows = false) {
    const auto a = previous.list, b = next.list;
    if (!(a.up || a.down) || !(b.up || b.down)) return {};
    const int dy = next.listShiftFrom(previous);
    if (!dy) return {};
    const int first = std::max(int(b.top), int(a.top) + dy);
    const int last = std::min(int(b.bottom), int(a.bottom) + dy);
    if (first >= last) return {};
    auto bytes = [](const TextureBands& bands) {
        size_t total = 0;
        for (auto r : bands) total += textureBytes(r);
        return total;
    };
    const size_t original = bytes(direct);
    if (original < 65536) return {};
    TextureScroll scroll{uint32_t(first), uint32_t(last), uint32_t(first - dy)};
    // Geometry only proposes a copy. Compare every pixel with the new
    // guest frame to account for stationary headers, text and exposed rows.
    addTextureDamage(damage, previous.bgra.data(), next.bgra.data(), next.width, next.height,
                     scroll, refreshVacatedRows);
    return bytes(damage) <= original / 2 ? scroll : TextureScroll{};
}

template<class Upload>
bool uploadTextureDamage(const TextureBands& bands, Upload upload) {
    D2D1_RECT_U pending{};
    for (auto r : bands) {
        if (!r.bottom) continue;
        if (pending.bottom) {
            D2D1_RECT_U combined{std::min(pending.left, r.left), pending.top,
                                 std::max(pending.right, r.right), r.bottom};
            // Coalesce adjacent bands when a small amount of extra traffic
            // avoids a separate graphics API call.
            if (textureBytes(combined) <= textureBytes(pending) + textureBytes(r) + 4096) {
                pending = combined;
                continue;
            }
            if (!upload(pending)) return false;
        }
        pending = r;
    }
    return !pending.bottom || upload(pending);
}
} // namespace iuwp
