// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from loader/macho.h pac_discriminator, 2026-12-15.
#pragma once
#include <cstdint>

namespace ioswine {
inline uint64_t discriminator(uint64_t slot, uint16_t diversity, bool address) {
    return address ? (slot & 0x0000ffffffffffffull) | (uint64_t(diversity) << 48) : diversity;
}
} // namespace ioswine
