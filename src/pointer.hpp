#pragma once
#include "display.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>

namespace iuwp {
struct PointerPosition { float x, y; };

// Invert the centered, aspect-preserving fit in the window's client area.
// As in ioswine's touch_input.c, ignore presses in the bars, but an active
// contact can move and lift outside the frame without losing its release.
inline std::optional<PointerPosition> mapPointer(double width, double height,
        uint32_t pixelsWide, uint32_t pixelsHigh, double x, double y, bool captured) {
    if (!(width > 0 && height > 0 && pixelsWide && pixelsHigh) ||
        !std::isfinite(width) || !std::isfinite(height) || !std::isfinite(x) || !std::isfinite(y))
        return {};
    // Keep the limiting dimension exact so a press at coordinate zero
    // cannot land in a rounding-sized bar after a fractional resize.
    double w = (std::min)(width, height * pixelsWide / pixelsHigh);
    double h = (std::min)(height, width * pixelsHigh / pixelsWide);
    if (!(w > 0 && h > 0)) return {};
    x = (x - (width - w) / 2) / w;
    y = (y - (height - h) / 2) / h;
    if (!captured && (x < 0 || x >= 1 || y < 0 || y >= 1)) return {};
    return PointerPosition{float(std::clamp(x, 0., 1.)), float(std::clamp(y, 0., 1.))};
}

class PointerQueue {
    std::mutex mutex;
    std::array<IuwpPointer, 64> events{};
    size_t head = 0, count = 0;
    std::optional<IuwpPointer> active;

public:
    std::optional<uint32_t> contact() {
        std::lock_guard lock(mutex);
        if (!active) return {};
        return active->id;
    }

    bool push(uint32_t phase, uint32_t id, PointerPosition position = {}) {
        std::lock_guard lock(mutex);
        // Reserve a slot for UP or CANCEL from the moment DOWN is accepted.
        // Under backpressure skip whole new gestures, never orphan a contact.
        if (phase == IUWP_POINTER_DOWN) {
            if (active || count + 2 > events.size()) return false;
        } else {
            if (!active || active->id != id) return false;
            if (phase == IUWP_POINTER_CANCEL) position = {active->x, active->y};
            else if (phase != IUWP_POINTER_MOVE && phase != IUWP_POINTER_UP) return false;
        }
        using namespace std::chrono;
        auto now = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
        IuwpPointer event{phase, id, position.x, position.y, uint64_t(now)};
        if (phase == IUWP_POINTER_UP || phase == IUWP_POINTER_CANCEL) active.reset();
        else active = event;
        if (phase == IUWP_POINTER_MOVE && count) {
            auto& last = events[(head + count - 1) % events.size()];
            if (last.phase == IUWP_POINTER_MOVE) {
                last = event;
                return true;
            }
            if (count + 2 > events.size()) return true;
        }
        events[(head + count) % events.size()] = event;
        ++count;
        return true;
    }

    std::optional<IuwpPointer> poll() {
        std::lock_guard lock(mutex);
        if (!count) return {};
        auto event = events[head];
        head = (head + 1) % events.size();
        --count;
        return event;
    }
};
} // namespace iuwp
