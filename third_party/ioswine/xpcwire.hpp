// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from libsystem_kernel/src/xpcwire.{c,h}, launchd.c and bsxpc.c, 2026-12-17.
#pragma once
#include <cstdint>
#include <cstring>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <vector>

namespace ioswine::xpc {
// String views borrow the caller's inline XPC body.
struct Message {
    std::optional<uint64_t> cid;
    std::optional<bool> reverse;
    std::optional<bool> firstBoolean;
    std::string_view command, selector, service, sceneID;
};

namespace detail {
constexpr uint32_t magic = 0x40585043, version = 5;
enum Type : uint32_t {
    nullValue = 0x1000, boolean = 0x2000, signedInt = 0x3000, unsignedInt = 0x4000,
    real = 0x5000, date = 0x7000, data = 0x8000, string = 0x9000, uuid = 0xa000,
    machSend = 0xd000, array = 0xe000, dictionary = 0xf000
};

enum class Field { other, lookup, name, channel, cid, reverse, command, selector, context, message,
                   service, firstArgument, sceneID };
struct Decoded {
    std::string_view name;
    Message message;
};

// Only a dictionary on the exact BoardServices path can supply a service name.
inline Field child(Field parent, std::string_view key) {
    if (parent == Field::lookup && key == "name") return Field::name;
    if (parent == Field::channel) {
        if (key == "bsxpc_CID") return Field::cid;
        if (key == "bsxpc_CIDr") return Field::reverse;
        if (key == "bsxpc") return Field::command;
        if (key == "bsxpc_SEL") return Field::selector;
        if (key == "bsxpc_context") return Field::context;
        if (key == "1") return Field::firstArgument;
    }
    if (parent == Field::firstArgument && key == "i") return Field::sceneID;
    if (parent == Field::context && key == "message") return Field::message;
    if (parent == Field::message && key == "s") return Field::service;
    return Field::other;
}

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
    bool text(std::string_view& result) {
        uint32_t size;
        if (!word(size) || !size || size > bytes.size() || bytes[size - 1] ||
            std::memchr(bytes.data(), 0, size - 1)) return false;
        result = {reinterpret_cast<const char*>(bytes.data()), size - 1};
        return padded(size);
    }
    bool value(unsigned depth, Field field, Decoded& out) {
        uint32_t type, size, low, high;
        if (depth > 16 || !word(type)) return false;
        switch (field) {
        case Field::name: return type == string && text(out.name);
        case Field::command: return type == string && text(out.message.command);
        case Field::selector: return type == string && text(out.message.selector);
        case Field::service: return type == string && text(out.message.service);
        case Field::firstArgument:
            if (type != boolean) break; // Other selectors take an object.
            if (!word(low) || low > 1) return false;
            out.message.firstBoolean = low != 0;
            return true;
        case Field::sceneID:
            if (type == string) return text(out.message.sceneID);
            break;
        case Field::cid:
            if (type != unsignedInt || !word(low) || !word(high)) return false;
            out.message.cid = low | (uint64_t(high) << 32);
            return true;
        case Field::reverse:
            if (type != boolean || !word(low) || low > 1) return false;
            out.message.reverse = low != 0;
            return true;
        case Field::other: break;
        default: if (type != dictionary) return false;
        }
        switch (type) {
        case nullValue: return true;
        case boolean: return word(low) && low <= 1;
        case signedInt: case unsignedInt: case real: case date: return advance(8);
        case uuid: return advance(16);
        case data: return word(size) && padded(size);
        case string: {
            std::string_view ignored;
            return text(ignored);
        }
        case array: case dictionary: {
            if (!word(size) || size > bytes.size()) return false;
            Reader nested{bytes.first(size)};
            uint32_t count;
            if (!nested.word(count) || count > nested.bytes.size() / 4) return false;
            std::set<std::string_view> keys;
            for (uint32_t i = 0; i < count; ++i) {
                std::string_view key;
                if (type == dictionary && (!nested.key(key) || !keys.insert(key).second)) return false;
                if (!nested.value(depth + 1, child(field, key), out)) return false;
            }
            return nested.bytes.empty() && advance(size);
        }
        default: return false; // Unknown values and values requiring Mach descriptors.
        }
    }
    bool body(uint32_t expectedMagic, Field root, Decoded& out) {
        uint32_t tag, format;
        return word(tag) && tag == expectedMagic && word(format) && format == version &&
               value(0, root, out) && bytes.empty();
    }
};
} // namespace detail

// The returned view borrows the caller's inline CPX@ body.
inline std::optional<std::string_view> lookupName(std::span<const uint8_t> body) {
    detail::Decoded out;
    if (!detail::Reader{body}.body(detail::magic, detail::Field::lookup, out) || out.name.empty()) return {};
    return out.name;
}

inline std::optional<Message> decode(std::span<const uint8_t> body, uint32_t magic = detail::magic) {
    detail::Decoded out;
    if (!detail::Reader{body}.body(magic, detail::Field::channel, out)) return {};
    return out.message;
}

namespace detail {
inline std::vector<uint8_t> writeReply(std::optional<int64_t> error, bool port, std::optional<uint64_t> pid,
                                       std::optional<uint64_t> execCount, std::optional<uint64_t> cid) {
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
            if (type != detail::boolean) word(uint32_t(value >> 32));
        }
    };
    word(detail::magic);
    word(detail::version);
    word(detail::dictionary);
    auto sizeOffset = body.size();
    word(0);
    word(unsigned(error.has_value()) + port + pid.has_value() + execCount.has_value() + (cid ? 2u : 0u));
    if (error) field("error", detail::signedInt, uint64_t(*error));
    if (cid) {
        field("bsxpc_CID", detail::unsignedInt, *cid);
        field("bsxpc_CIDr", detail::boolean, 1);
    }
    if (pid) field("req_pid", detail::unsignedInt, *pid);
    if (execCount) field("rec_execcnt", detail::unsignedInt, *execCount);
    if (port) field("port", detail::machSend);
    auto size = uint32_t(body.size() - sizeOffset - 4);
    for (unsigned i = 0; i < 4; ++i) body[sizeOffset + i] = uint8_t(size >> (8 * i));
    return body;
}
} // namespace detail

// A mach_send slot consumes a descriptor in the enclosing Mach message.
// The caller owns the right and builds that descriptor separately.
inline std::vector<uint8_t> reply(int64_t error, bool port = false,
                                  std::optional<uint64_t> pid = {},
                                  std::optional<uint64_t> execCount = {}) {
    return detail::writeReply(error, port, pid, execCount, {});
}

inline std::vector<uint8_t> channelReply(uint64_t cid, std::optional<int64_t> error = 0) {
    return detail::writeReply(error, false, {}, {}, cid);
}
} // namespace ioswine::xpc
