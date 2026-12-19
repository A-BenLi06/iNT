#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>

namespace iuwp {
inline bool randomBytes(void* buffer, ULONG count) {
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(buffer), count,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}
}
