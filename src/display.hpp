#pragma once
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace iuwp {
struct Frame {
    uint32_t width, height;
    std::vector<uint8_t> bgra;
};
using Present = std::function<void(Frame)>;

// Logical window bounds in points and the corresponding pixel scale.
// A command-line launch has no window unless a display is explicitly supplied.
struct Display {
    float width = 0, height = 0, scale = 1;
    bool available() const {
        return width > 0 && height > 0 && scale > 0 &&
               std::isfinite(width * scale) && std::isfinite(height * scale);
    }
};
} // namespace iuwp
