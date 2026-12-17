#pragma once
#include "guest/present.h"
#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iuwp {
struct Frame {
    uint32_t width, height;
    std::vector<uint8_t> bgra;
};
using Present = std::function<void(Frame)>;
using PollPointer = std::function<std::optional<IuwpPointer>()>;
// A clipboard action travels with a host shortcut. Only the IuwpInput
// subobject crosses the guest boundary. There is no ambient clipboard API.
struct ClipboardAction {
    std::function<bool(std::u16string_view)> copy;
    std::function<std::optional<std::u16string>()> paste;
};
struct PendingInput : IuwpInput {
    ClipboardAction clipboard;
};
using PollInput = std::function<std::optional<PendingInput>()>;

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
