// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>

extern "C" {
void* phase3_open();
void phase3_close(void*);
uint32_t phase3_call(void*, uint32_t, uint32_t, unsigned char*);
}

// Owned by one Process. Its local ports never enter the session namespace.
class Phase3 {
    void* task = nullptr;
public:
    Phase3() = default;
    Phase3(const Phase3&) = delete;
    ~Phase3() { if (task) phase3_close(task); }

    uint32_t call(auto& process, const auto& a) {
        unsigned char data[36]{};
        if (a[0] < 1 || a[0] > 5 || a[1] > UINT32_MAX) return 4;
        if (a[0] == 4 && !process.copyIn(a[2], data, 28)) return 4;
        if (a[0] == 5 && !process.accessible(a[2], sizeof data, 2)) return 4;
        if (!task) task = phase3_open();
        if (!task) return 0xffffffffu;
        auto result = phase3_call(task, a[0], a[1], data);
        if (!result && a[0] == 5 && !process.copyOut(a[2], data, sizeof data)) return 4;
        return result;
    }
};
