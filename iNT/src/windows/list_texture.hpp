#pragma once
#include "../runtime/display.hpp"
#include <cstdio>
#include <stdexcept>

namespace iuwp {
// Called once on the producer thread, before making the frame visible.
// Preserve the ordinary edge bands for printing and software fallback.
inline void prepareListTexture(Frame& frame, bool layerServer, bool trace) {
    const auto list = frame.list;
    if (!list.up && !list.down && frame.listTexture.empty()) return;
    if (list.top >= list.bottom || list.bottom > frame.height ||
        list.up > frame.height || list.down > frame.height)
        throw std::runtime_error("invalid list geometry");
    const size_t stride = size_t(frame.width) * 4;
    size_t above = iuwp_edge_rows(list, frame.height, 1) * stride;
    size_t below = iuwp_edge_rows(list, frame.height, 0) * stride;
    const size_t first = stride * list.top, last = stride * list.bottom;
    auto& texture = frame.listTexture;
    if (!texture.empty() && (!frame.edges.empty() || !(above + below) ||
                             texture.size() != above + last - first + below))
        throw std::runtime_error("invalid list texture");
    if (!frame.edges.empty() && frame.edges.size() != above + below)
        throw std::runtime_error("invalid list edge data");
    // An overlapping window or a transparent gutter invalidates prediction.
    if (frame.bgra[first + 3] != 255) frame.list = {};
    for (uint32_t layer = 1; frame.list.bottom && layer < frame.layers; ++layer) {
        auto data = frame.bgra.data() + stride * frame.height * layer;
        if (std::any_of(data + first, data + last, [](uint8_t b) { return b != 0; }))
            frame.list = {};
    }
    if (!frame.list.bottom) {
        texture.clear();
        frame.edges.clear();
        return;
    }
    auto& pixels = texture.empty() ? frame.edges : texture;
    for (size_t i = 0; i < pixels.size(); i += 4) {
        unsigned inverse = 255 - pixels[i + 3];
        if (!inverse) continue;
        for (unsigned c = 0; c < 3; ++c) {
            unsigned v = pixels[i+c] + (frame.bgra[first+c] * inverse + 127) / 255;
            pixels[i+c] = uint8_t(std::min(v, 255u));
        }
        pixels[i+3] = 255;
    }
    if (texture.empty()) return;
    const auto* expected = frame.bgra.data() + first;
    auto* actual = texture.data() + above;
    auto visible = last - first;
    // A tab bar can cover the very last row of the nominal viewport with
    // a hairline. Pin that row only if the entire width disagrees.
    bool footer = frame.width > 1 && list.bottom < frame.height;
    for (size_t i = visible - stride; footer && i < visible; i += 4)
        footer = expected[i+3] == 255 && std::memcmp(expected + i, actual + i, 4);
    if (footer) visible -= stride;
    // Independent CoreGraphics draws can round antialiasing by one code
    // value. Keep exact window colors for those pixels. Reject a sibling
    // view or any other larger discrepancy anywhere in the moving band.
    size_t rounded = 0;
    if (layerServer && std::memcmp(expected, actual, visible)) {
        for (size_t i = 0; i < visible; i += 4) {
            if (!std::memcmp(expected + i, actual + i, 4)) continue;
            if (expected[i+3] != 255 || std::abs(expected[i] - actual[i]) > 1 ||
                std::abs(expected[i+1] - actual[i+1]) > 1 ||
                std::abs(expected[i+2] - actual[i+2]) > 1) break;
            std::memcpy(actual + i, expected + i, 4);
            ++rounded;
        }
    }
    bool matches = layerServer && !std::memcmp(expected, actual, visible);
    if (matches && footer) {
        // The underlying row becomes the first offscreen row. Recompute
        // the two limits since shortening the viewport can change either.
        --frame.list.bottom;
        size_t newAbove = iuwp_edge_rows(frame.list, frame.height, 1) * stride;
        below = iuwp_edge_rows(frame.list, frame.height, 0) * stride;
        texture.erase(texture.begin(), texture.begin() + (above - newAbove));
        above = newAbove;
        texture.resize(above + visible + below);
    }
    if (trace)
        std::fprintf(stderr, "desktop subtree frame=%u viewport=%u..%u rounded=%zu attached=%d\n",
                     frame.retainedFrame, list.top, frame.list.bottom, rounded, int(matches));
    frame.edges.reserve(above + below);
    frame.edges.insert(frame.edges.end(), texture.begin(), texture.begin() + above);
    frame.edges.insert(frame.edges.end(), texture.end() - below, texture.end());
    if (!matches) texture.clear();
}
} // namespace iuwp
