#pragma once
#include "../runtime/display.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>

namespace iuwp {
struct PointerPosition { float x, y; };

// The window thread owns the visuals. The input consumer may trail it by
// several moves or even a whole press with the same pointer ID.
class ComposedPan {
    std::atomic<uint64_t> shown{0};
public:
    void reset() { shown = 0; }
    void painted(uint64_t press, const Frame& frame, int shift, bool composed) {
        shown = composed && shift && frame.retainedFrame && !frame.recoveredRows &&
                frame.edgeBand(shift).rows == std::abs(shift)
            ? (press << 32) | frame.retainedFrame : 0;
    }
    uint32_t frameFor(uint64_t press) const {
        auto value = shown.load();
        return uint32_t(value >> 32) == uint32_t(press) ? uint32_t(value) : 0;
    }
};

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

// Sequence numbers count coalesced wheel events, not Windows messages.
struct WheelBatch { uint64_t sequence; float delta; };

class PointerQueue {
    static constexpr size_t capacity = 64;
    std::mutex mutex;
    std::array<PendingInput, capacity> events{};
    size_t head = 0, count = 0;
    std::optional<IuwpPointer> active;
    std::optional<PointerPosition> lastWheel;
    uint64_t lastPointerTime = 0, wheelSequence = 0;

    static uint64_t timestamp() {
        using namespace std::chrono;
        return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    }

    PendingInput& append() {
        return events[(head + count++) % capacity];
    }

    PendingInput pop() {
        // Clear consumed text before reusing a slot for a shorter event.
        auto event = std::exchange(events[head], PendingInput{});
        head = (head + 1) % capacity;
        --count;
        if (event.key == IUWP_KEY_WHEEL) lastWheel = PointerPosition{event.pointer.x, event.pointer.y};
        else lastWheel.reset();
        return event;
    }

public:
    bool wheelWaiting() {
        std::lock_guard lock(mutex);
        if (!count || !lastWheel) return false;
        const auto& next = events[head];
        return next.key == IUWP_KEY_WHEEL && next.wheel != 0 &&
               next.pointer.x == lastWheel->x && next.pointer.y == lastWheel->y;
    }

    bool empty() {
        std::lock_guard lock(mutex);
        return count == 0;
    }

    std::optional<uint32_t> contact() {
        std::lock_guard lock(mutex);
        if (!active) return {};
        return active->id;
    }

private:
    bool pushAt(uint32_t phase, uint32_t id, PointerPosition position, uint64_t time) {
        // Reserve a slot for UP or CANCEL from the moment DOWN is accepted.
        // Under backpressure skip whole new gestures, never orphan a contact.
        if (phase == IUWP_POINTER_DOWN) {
            if (active || count + 2 > events.size()) return false;
        } else {
            if (!active || active->id != id) return false;
            if (phase == IUWP_POINTER_CANCEL) position = {active->x, active->y};
            else if (phase != IUWP_POINTER_MOVE && phase != IUWP_POINTER_UP) return false;
        }
        lastPointerTime = std::max(time, lastPointerTime + 1);
        IuwpPointer event{phase, id, position.x, position.y, lastPointerTime};
        if (phase == IUWP_POINTER_UP || phase == IUWP_POINTER_CANCEL) active.reset();
        else active = event;
        if (phase == IUWP_POINTER_MOVE) {
            // ioswine touch.c keeps the first pair for the pan threshold
            // and the last pair for velocity. Never compact across a key.
            auto prior = [&](size_t back) -> IuwpPointer& {
                return events[(head + count - back) % capacity].pointer;
            };
            size_t moves = 0;
            while (moves < count && moves < IUWP_MOVE_HISTORY && prior(moves + 1).phase == phase &&
                   prior(moves + 1).id == id) ++moves;
            if (moves == IUWP_MOVE_HISTORY) {
                prior(2) = prior(1);
                prior(1) = event;
                return true;
            }
            if (count + 2 > capacity) {
                if (moves) prior(1) = event;
                return true;
            }
        }
        append().pointer = event;
        return true;
    }

public:
    bool push(uint32_t phase, uint32_t id, PointerPosition position = {}) {
        std::lock_guard lock(mutex);
        return pushAt(phase, id, position, timestamp());
    }

    struct Sample { PointerPosition point; uint64_t ageNs; };

    // GetPointerInfoHistory returns the newest sample first. Publish a
    // whole batch before the guest can poll it, keeping the hardware timing
    // and the same pan/velocity compaction rules as individual mouse moves.
    bool pushHistory(uint32_t phase, uint32_t id, std::span<const Sample> history) {
        std::lock_guard lock(mutex);
        if (history.empty() || (phase != IUWP_POINTER_MOVE && history.size() != 1)) return false;
        auto now = timestamp();
        for (auto it = history.rbegin(); it != history.rend(); ++it) {
            if (!pushAt(phase, id, it->point, now - std::min(it->ageNs, now))) return false;
        }
        return true;
    }

    bool wheel(PointerPosition point, float delta, WheelBatch* batch = nullptr) {
        std::lock_guard lock(mutex);
        if (active || !std::isfinite(delta) || !delta) return false;
        auto* last = count ? &events[(head + count - 1) % capacity] : nullptr;
        // Trackpads may send many partial detents between two UIKit ticks.
        // Coalesce only consecutive events over the same target.
        if (last && last->key == IUWP_KEY_WHEEL && last->pointer.x == point.x && last->pointer.y == point.y) {
            last->wheel = std::clamp(last->wheel + delta, -1.f, 1.f);
            if (batch) *batch = {wheelSequence, last->wheel};
            return true;
        }
        if (count == capacity) return false;
        auto& entry = append();
        entry.key = IUWP_KEY_WHEEL;
        entry.pointer.x = point.x;
        entry.pointer.y = point.y;
        entry.wheel = std::clamp(delta, -1.f, 1.f);
        ++wheelSequence;
        if (batch) *batch = {wheelSequence, entry.wheel};
        return true;
    }

    // Replay a complete, already sampled 350 ms gesture. Capture scripts
    // start it only on an empty queue. A slow render cannot stretch it.
    bool swipe(PointerPosition from, PointerPosition to) {
        std::lock_guard lock(mutex);
        if (active || count) return false;
        constexpr uint64_t ms = 1'000'000, duration = 350 * ms;
        auto now = timestamp();
        auto start = std::max(lastPointerTime + 1, now > duration ? now - duration : uint64_t{1});
        pushAt(IUWP_POINTER_DOWN, 1, from, start);
        for (unsigned i = 1; i < 10; ++i) {
            auto f = i / 10.f;
            pushAt(IUWP_POINTER_MOVE, 1, {from.x + (to.x - from.x) * f,
                   from.y + (to.y - from.y) * f}, start + i * duration / 10);
        }
        return pushAt(IUWP_POINTER_UP, 1, to, start + duration);
    }

    bool pushKey(uint32_t key, std::u16string_view text = {}, ClipboardAction clipboard = {}) {
        std::lock_guard lock(mutex);
        if (bool(clipboard.copy) != writesClipboard(key) || bool(clipboard.paste) != readsClipboard(key))
            return false;
        const auto available = capacity - count - active.has_value();
        if (key != IUWP_KEY_TEXT) {
            if (!available || !text.empty() || key < IUWP_KEY_DELETE || key == IUWP_KEY_WHEEL ||
                key > IUWP_KEY_FORWARD_DELETE) return false;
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

    bool pushDocumentDrop(TakeDocuments take) {
        std::lock_guard lock(mutex);
        if (!take || count + active.has_value() == capacity) return false;
        auto& event = append();
        event.key = IUWP_INPUT_DOCUMENT_DROP;
        event.documents = std::move(take);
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
