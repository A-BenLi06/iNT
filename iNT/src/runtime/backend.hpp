#pragma once
#include "mounts.hpp"

namespace iuwp {
struct Image;

// One implementation is linked into each host (Unicorn, native ARM64 or the WSM probe).
int run(const Image&, Bytes, std::span<const std::string>, const Mounts&);
}
