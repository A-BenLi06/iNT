// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "pointer.hpp"
#include <windows.h>
#include <windowsx.h>

namespace iuwp {
struct PointerChange { unsigned phase; PointerPosition point; };

// Windows implicitly captures a primary touch or pen on contact. Keep
// its 16-bit ID separate from the mouse (1). The viewport is in screen pixels.
template<class ReadHistory>
std::optional<PointerChange> windowPointer(PointerQueue& pointers, RECT r, UINT message,
                                           WPARAM flags, LPARAM location, ReadHistory readHistory) {
    UINT32 native = GET_POINTERID_WPARAM(flags);
    uint32_t id = 0x10000u | native;
    auto cancel = [&]() -> std::optional<PointerChange> {
        if (!pointers.push(IUWP_POINTER_CANCEL, id)) return {};
        return PointerChange{IUWP_POINTER_CANCEL, {}};
    };
    auto active = pointers.contact();
    bool press = message == WM_POINTERDOWN;
    if (press) {
        if (active || !IS_POINTER_PRIMARY_WPARAM(flags) || !IS_POINTER_FIRSTBUTTON_WPARAM(flags) ||
            IS_POINTER_CANCELED_WPARAM(flags)) return {};
    } else if (active != id) return {};
    if (message == WM_POINTERCAPTURECHANGED || IS_POINTER_CANCELED_WPARAM(flags) ||
        (message == WM_POINTERUPDATE && !IS_POINTER_INCONTACT_WPARAM(flags))) return cancel();

    LONG w = r.right - r.left, h = r.bottom - r.top;
    unsigned phase = press ? IUWP_POINTER_DOWN : message == WM_POINTERUP ? IUWP_POINTER_UP : IUWP_POINTER_MOVE;
    constexpr UINT32 limit = 64;
    POINTER_INFO history[limit];
    PointerQueue::Sample samples[limit];
    UINT32 count = phase == IUWP_POINTER_MOVE ? limit : 1;
    bool recorded = readHistory(native, &count, history) && count;
    // On truncation Windows reports the total available, not the number copied.
    count = recorded ? std::min(count, phase == IUWP_POINTER_MOVE ? limit : 1u) : 1;
    LARGE_INTEGER now{}, frequency{};
    bool precise = recorded && QueryPerformanceCounter(&now) && QueryPerformanceFrequency(&frequency);
    DWORD tick = GetTickCount();
    for (UINT32 i = 0; i < count; ++i) {
        POINT pt{GET_X_LPARAM(location), GET_Y_LPARAM(location)};
        uint64_t age = 0;
        if (recorded) {
            const auto& sample = history[i];
            if (sample.pointerId != native || (sample.pointerFlags & POINTER_FLAG_CANCELED))
                return cancel();
            pt = sample.ptPixelLocation;
            if (precise && sample.PerformanceCount) {
                uint64_t counter = now.QuadPart;
                if (sample.PerformanceCount < counter)
                    age = uint64_t((counter - sample.PerformanceCount) * (1e9 / frequency.QuadPart));
            } else if (sample.dwTime && tick - sample.dwTime < 0x80000000u) {
                age = uint64_t(tick - sample.dwTime) * 1000000;
            }
        }
        auto p = mapPointer(w, h, w, h, double(pt.x) - r.left, double(pt.y) - r.top, !press);
        if (!p) return cancel();
        samples[i] = {*p, age};
    }
    if (!pointers.pushHistory(phase, id, {samples, count})) return {};
    return PointerChange{phase, samples[0].point};
}
} // namespace iuwp
