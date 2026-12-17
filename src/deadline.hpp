#pragma once
#include "kernel/commpage.h"

namespace iuwp {
// commpage::absolute_time() and steady_clock use the same epoch. Convert
// whole seconds first to avoid overflow on distant Mach deadlines.
inline std::chrono::steady_clock::time_point machDeadline(uint64_t ticks) {
    using namespace std::chrono;
    using namespace idroid::commpage;
    using Time = steady_clock::time_point;
    auto whole = ticks / kFrequency;
    auto max = Time::max().time_since_epoch();
    if (whole > uint64_t(duration_cast<seconds>(max).count())) return Time::max();
    auto base = Time(seconds(whole));
    auto tail = ceil<steady_clock::duration>(Ticks(ticks % kFrequency));
    return tail > Time::max() - base ? Time::max() : base + tail;
}
} // namespace iuwp
