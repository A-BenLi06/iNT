#pragma once
#include "guest/present.h"
#include <algorithm>
#include <atomic>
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
    uint32_t layers = 1;
    IuwpList list{};
    std::vector<uint8_t> edges{};

    struct EdgeBand { int source, destination, rows; };
    EdgeBand edgeBand(int shift) const {
        if (edges.empty() || !shift) return {};
        int above = int(iuwp_edge_rows(list, height, 1));
        if (shift > 0) {
            int rows = std::min(above, shift);
            return {above - rows, int(list.top) + shift - rows, rows};
        }
        return {above, int(list.bottom) + shift, std::min(int(iuwp_edge_rows(list, height, 0)), -shift)};
    }

    // ioswine layer_scene.h texture draws with unit opacity and full UVs.
    // Keep the original stack until a CPU consumer actually needs pixels.
    void flatten() {
        if (layers == 1) return;
        size_t bytes = size_t(width) * height * 4;
        for (size_t offset = bytes; offset < bgra.size(); offset += bytes) {
            for (size_t i = 0; i < bytes; i += 4) {
                auto src = bgra.data() + offset + i;
                unsigned inverse = 255 - src[3];
                for (unsigned c = 0; c < 4; ++c) {
                    unsigned v = src[c] + (bgra[i + c] * inverse + 127) / 255;
                    bgra[i + c] = uint8_t(v > 255 ? 255 : v);
                }
            }
        }
        bgra.resize(bytes);
        layers = 1;
    }
};
using Present = std::function<void(Frame)>;

// Each session has one producer, either Win32 or a capture script. Preserve
// minimize/restore pairs even when UIKit spends seconds rendering a frame.
class SceneVisibility {
    std::atomic<uint64_t> requested{0};
    std::atomic<bool> closing{false};
    uint64_t sent = 0; // Guest thread only, including the display polls.
public:
    static constexpr uint64_t closeTimeoutMs = 12000;
    void show(bool visible) {
        if (closing) return;
        auto count = requested.load();
        bool wasVisible = !(count & 1);
        if (visible != wasVisible) requested = count + 1;
    }
    void close() {
        show(false);
        closing = true;
    }
    // Wait for UIKit to observe the previous change before sending another.
    bool pending(bool background) const {
        return background == bool(sent & 1) && sent != requested.load();
    }
    void delivered() { ++sent; }
    bool terminateInBackground() const {
        return closing && (sent & 1) && sent == requested.load();
    }
};
using PollPointer = std::function<std::optional<IuwpPointer>()>;
// A clipboard action travels with a host shortcut. Only the IuwpInput
// subobject crosses the guest boundary. There is no ambient clipboard API.
struct ClipboardAction {
    std::function<bool(std::u16string_view)> copy;
    std::function<std::optional<std::u16string>()> paste;
};
inline bool writesClipboard(uint32_t key) {
    return key == IUWP_KEY_COPY || key == IUWP_KEY_CUT || key == IUWP_KEY_EXPORT_BOARD;
}
inline bool readsClipboard(uint32_t key) {
    return key == IUWP_KEY_PASTE || key == IUWP_KEY_IMPORT_BOARD;
}
struct PendingInput : IuwpInput {
    ClipboardAction clipboard;
};
using PollInput = std::function<std::optional<PendingInput>()>;
// Only staged guest paths cross into the display service.
// A missing filter signals a rejected mode. An empty filter permits any file.
struct PickFilter {
    std::string_view types;
    bool photo = false;
    bool multiple = false;
};
using PickDocument = std::function<std::vector<std::string>(std::optional<PickFilter>)>;

inline bool validDocumentTypes(std::string_view types) {
    if (types.empty()) return true;
    bool start = true;
    for (char c : types) {
        if (c == ';') {
            if (start) return false;
            start = true;
        } else {
            if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') &&
                c != '-' && c != '_' && c != '+' && !(c == '.' && !start)) return false;
            start = false;
        }
    }
    return !start;
}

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
