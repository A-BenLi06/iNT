#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>

namespace iuwp {
// A host window may stay open after the initial execution budget. Give
// credit only for time actually spent idle while waiting for input.
class InteractiveBudget {
    using Clock = std::chrono::steady_clock;
    bool visible = false, waiting = false;
    Clock::duration duration{};
    uint64_t instructions = 0;
public:
    void configure(Clock::duration interval, uint64_t limit) {
        duration = interval;
        instructions = limit;
    }
    void submitted() { visible = true; }
    void polled(bool empty) { waiting = visible && empty; }
    void idle(Clock::time_point before, Clock::time_point after,
              Clock::time_point& deadline, uint64_t& remaining) {
        if (!std::exchange(waiting, false) || before >= deadline || after <= before ||
            duration <= Clock::duration::zero()) return;
        // Exclude this sleep from active time and refill at one second of
        // execution per second asleep. Neither credit exceeds its initial cap.
        auto elapsed = (std::min)(after - before, duration);
        deadline = after + (std::min)(duration, deadline - before + elapsed);
        if (remaining >= instructions) return;
        auto credit = double(instructions) * (double(elapsed.count()) / double(duration.count()));
        auto room = instructions - remaining;
        remaining += credit >= double(room) ? room : uint64_t(credit);
    }
};
} // namespace iuwp
