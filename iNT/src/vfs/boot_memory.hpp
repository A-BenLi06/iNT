#pragma once
#include <cstdint>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace iuwp {
// Private to one boot tree. Names are guest bytes, never host object names.
struct BootMemory {
    static constexpr size_t capacity = 16u << 20;
    struct Object {
        char name[32];
        uint32_t uid, gid, mode, offset;
        LONG length;
    };
    LONG busy;
    uint32_t used, count;
    Object objects[128];
    alignas(64) uint8_t data[capacity];

    struct Lock {
        BootMemory* owner = nullptr;
        explicit Lock(BootMemory& pool) {
            for (int i = 0; i < 100; ++i) {
                if (!InterlockedCompareExchange(&pool.busy, 1, 0)) { owner = &pool; break; }
                Sleep(1);
            }
        }
        ~Lock() { if (owner) InterlockedExchange(&owner->busy, 0); }
    };
};
}
