#pragma once
#include "display.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>
#include <string_view>
#include <utility>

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
    static constexpr size_t capacity = 64;
    std::mutex mutex;
    std::array<PendingInput, capacity> events{};
    size_t head = 0, count = 0;
    std::optional<IuwpPointer> active;

    PendingInput& append() {
        return events[(head + count++) % capacity];
    }

    PendingInput pop() {
        // Clear consumed text before reusing a slot for a shorter event.
        auto event = std::exchange(events[head], PendingInput{});
        head = (head + 1) % capacity;
        --count;
        return event;
    }

public:
    bool empty() {
        std::lock_guard lock(mutex);
        return count == 0;
    }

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
            auto& last = events[(head + count - 1) % events.size()].pointer;
            if (last.phase == IUWP_POINTER_MOVE) {
                last = event;
                return true;
            }
            if (count + 2 > events.size()) return true;
        }
        append().pointer = event;
        return true;
    }

    bool pushKey(uint32_t key, std::u16string_view text = {}, ClipboardAction clipboard = {}) {
        std::lock_guard lock(mutex);
        if (bool(clipboard.copy) != (key == IUWP_KEY_COPY || key == IUWP_KEY_CUT) ||
            bool(clipboard.paste) != (key == IUWP_KEY_PASTE)) return false;
        const auto available = capacity - count - active.has_value();
        if (key != IUWP_KEY_TEXT) {
            if (!available || !text.empty() || key < IUWP_KEY_DELETE || key > IUWP_KEY_PASTE) return false;
            auto& entry = append();
            entry.key = key;
            entry.clipboard = std::move(clipboard);
            return true;
        }
        if (text.empty()) return false;
        auto* last = count ? &events[(head + count - 1) % capacity] : nullptr;
        constexpr size_t limit = std::size(IuwpInput{}.text);
        // Plan the whole insertion before changing the queue. Chunk zero
        // extends adjacent text only. Never split a surrogate pair.
        std::array<size_t, capacity + 1> lengths{};
        size_t chunk = 0, room = last && last->key == key ? limit - last->length : 0;
        for (size_t i = 0; i < text.size();) {
            auto c = text[i++];
            size_t units = 1;
            if (c >= 0xd800 && c <= 0xdbff) {
                if (i == text.size() || text[i] < 0xdc00 || text[i] > 0xdfff) return false;
                ++i;
                units = 2;
            } else if (!c || (c >= 0xdc00 && c <= 0xdfff)) return false;
            if (units > room) {
                if (++chunk > available) return false;
                room = limit;
            }
            lengths[chunk] += units;
            room -= units;
        }
        for (size_t i = 0; i <= chunk; ++i) {
            if (!lengths[i]) continue;
            auto& event = i ? append() : *last;
            event.key = key;
            std::copy_n(text.data(), lengths[i], event.text + event.length);
            event.length += uint32_t(lengths[i]);
            text.remove_prefix(lengths[i]);
        }
        return true;
    }

    std::optional<PendingInput> pollInput() {
        std::lock_guard lock(mutex);
        if (!count) return {};
        return pop();
    }

    std::optional<IuwpPointer> poll() {
        std::lock_guard lock(mutex);
        // Older guests never call pollInput. Discard intervening keys to
        // keep a keyboard event from blocking their next touch indefinitely.
        while (count) {
            auto event = pop();
            if (!event.key) return event.pointer;
        }
        return {};
    }
};
} // namespace iuwp
