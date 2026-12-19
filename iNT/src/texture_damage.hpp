// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace iuwp {
struct TextureScroll {
    uint32_t first, last, source;
};

template<size_t Count>
void addTextureDamage(std::array<D2D1_RECT_U, Count>& bands, const uint8_t* before,
                      const uint8_t* after, uint32_t width, uint32_t height, TextureScroll scroll = {}) {
    size_t pitch = size_t(width) * 4;
    const uint32_t rows = (height + Count - 1) / Count;
    // Merge damage across paints skipped while the application is occluded.
    for (uint32_t y = 0; y < height; ++y, after += pitch) {
        const uint32_t from = y >= scroll.first && y < scroll.last ? scroll.source + (y - scroll.first) : y;
        const auto* old = before + from * pitch;
        if (!std::memcmp(old, after, pitch)) continue;
        auto& rect = bands[y / rows];
        if (!rect.bottom) rect = {width, y, 0, y + 1};
        if (y < rect.top) rect.top = y;
        if (y >= rect.bottom) rect.bottom = y + 1;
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
} // namespace iuwp
