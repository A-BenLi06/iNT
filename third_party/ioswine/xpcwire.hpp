// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from libsystem_kernel/src/xpcwire.{c,h} and launchd.c, 2026-12-17.
#pragma once
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ioswine::xpc {
namespace detail {
constexpr uint32_t magic = 0x40585043, version = 5;
enum Type : uint32_t {
    nullValue = 0x1000, boolean = 0x2000, signedInt = 0x3000, unsignedInt = 0x4000,
    real = 0x5000, date = 0x7000, data = 0x8000, string = 0x9000, uuid = 0xa000,
    machSend = 0xd000, array = 0xe000, dictionary = 0xf000
};

// A container's size includes its count, but excludes its type and size words.
// Give each nested reader only the bytes covered by that size.
struct Reader {
    std::span<const uint8_t> bytes;

    bool advance(size_t count) {
        if (count > bytes.size()) return false;
        bytes = bytes.subspan(count);
        return true;
    }
    bool word(uint32_t& value) {
        if (bytes.size() < 4) return false;
        value = uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8) |
                (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
        return advance(4);
    }
    bool padded(size_t size) {
        return advance(size) && advance((4 - size % 4) % 4);
    }
    bool key(std::string_view& result) {
        if (bytes.empty()) return false;
        auto end = static_cast<const uint8_t*>(std::memchr(bytes.data(), 0, bytes.size()));
        if (!end) return false;
        result = {reinterpret_cast<const char*>(bytes.data()), size_t(end - bytes.data())};
        return padded(result.size() + 1);
    }
    bool value(unsigned depth, std::optional<std::string_view>& name, bool capture = false) {
        uint32_t type, size;
        if (depth > 16 || !word(type)) return false;
        if (!depth && type != dictionary) return false;
        if (capture && (name || type != string)) return false;
        switch (type) {
        case nullValue: return true;
        case boolean: return advance(4);
        case signedInt: case unsignedInt: case real: case date: return advance(8);
        case uuid: return advance(16);
        case data: return word(size) && padded(size);
        case string:
            if (!word(size) || !size || size > bytes.size() || bytes[size - 1] ||
                std::memchr(bytes.data(), 0, size - 1)) return false;
            if (capture) name = std::string_view(reinterpret_cast<const char*>(bytes.data()), size - 1);
            return padded(size);
        case array: case dictionary: {
            if (!word(size) || size > bytes.size()) return false;
            Reader nested{bytes.first(size)};
            uint32_t count;
            if (!nested.word(count) || count > nested.bytes.size() / 4) return false;
            for (uint32_t i = 0; i < count; ++i) {
                std::string_view field;
                if (type == dictionary && !nested.key(field)) return false;
                if (!nested.value(depth + 1, name, !depth && field == "name")) return false;
            }
            return nested.bytes.empty() && advance(size);
        }
        default: return false; // Unknown values and values requiring Mach descriptors.
        }
    }
};
} // namespace detail

// The returned view borrows the caller's inline CPX@ body.
inline std::optional<std::string_view> lookupName(std::span<const uint8_t> body) {
    detail::Reader reader{body};
    uint32_t magic, version;
    std::optional<std::string_view> name;
    if (!reader.word(magic) || magic != detail::magic || !reader.word(version) ||
        version != detail::version || !reader.value(0, name) || !reader.bytes.empty() ||
        !name || name->empty()) return {};
    return name;
}

// A mach_send slot consumes a descriptor in the enclosing Mach message.
// The caller owns the right and builds that descriptor separately.
inline std::vector<uint8_t> reply(int64_t error, bool port = false,
                                  std::optional<uint64_t> pid = {},
                                  std::optional<uint64_t> execCount = {}) {
    std::vector<uint8_t> body;
    auto word = [&](uint32_t value) {
        for (unsigned shift = 0; shift < 32; shift += 8) body.push_back(uint8_t(value >> shift));
    };
    auto field = [&](std::string_view key, detail::Type type, uint64_t value = 0) {
        body.insert(body.end(), key.begin(), key.end());
        do body.push_back(0); while (body.size() % 4);
        word(type);
        if (type != detail::machSend) {
            word(uint32_t(value));
            word(uint32_t(value >> 32));
        }
    };
    word(detail::magic);
    word(detail::version);
    word(detail::dictionary);
    auto sizeOffset = body.size();
    word(0);
    word(1u + port + pid.has_value() + execCount.has_value());
    field("error", detail::signedInt, uint64_t(error));
    if (pid) field("req_pid", detail::unsignedInt, *pid);
    if (execCount) field("rec_execcnt", detail::unsignedInt, *execCount);
    if (port) field("port", detail::machSend);
    auto size = uint32_t(body.size() - sizeOffset - 4);
    for (unsigned i = 0; i < 4; ++i) body[sizeOffset + i] = uint8_t(size >> (8 * i));
    return body;
}
} // namespace ioswine::xpc
