#pragma once
#include <cstdint>
#include <optional>
#include <span>

namespace iuwp {
using Bytes = std::span<const uint8_t>;
enum class NetworkMode { off, loopback, client };

struct Result {
    uint64_t value;
    bool error = false;
    std::optional<uint32_t> second{};
};
}
