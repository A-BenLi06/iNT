#pragma once
#include <cmath>
#include <cstdint>

namespace iuwp {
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
