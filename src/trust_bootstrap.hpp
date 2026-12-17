// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e libsystem_kernel/src/{launchd.c,trust_bridge.c,xpcwire.c}.
#pragma once
#include "../third_party/ioswine/scene.hpp"
#include "../third_party/ioswine/trust_request.hpp"
#include <cstring>
#include <set>
#include <span>
#include <string_view>
#include <vector>

namespace iuwp::trust {
namespace bootstrap {
inline bool dictionary(std::span<const uint8_t> body, ioswine::trust::detail::xw_value& root) {
    namespace wire = ioswine::xpc::detail;
    wire::Reader reader{body};
    uint32_t magic, version;
    return reader.word(magic) && magic == wire::magic && reader.word(version) && version == wire::version &&
           ioswine::trust::detail::scan(reader, root) && reader.bytes.empty() && root.type == wire::dictionary;
}

// scan() already bounds nesting and rejects Mach types. The trust bridge
// interprets data over 16 KiB as a memory entry even if inline bytes follow.
inline bool inlineValue(ioswine::trust::detail::xw_value v) {
    namespace wire = ioswine::xpc::detail;
    if (v.type == wire::data) return v.len <= 16384;
    if (v.type != wire::dictionary && v.type != wire::array) return true;
    std::set<std::string_view> keys;
    for (uint32_t i = 0; i < v.count; ++i) {
        std::string_view key;
        if (v.type == wire::dictionary && (!v.entries.key(key) || !keys.insert(key).second)) return false;
        ioswine::trust::detail::xw_value item;
        if (!ioswine::trust::detail::scan(v.entries, item) || !inlineValue(item)) return false;
    }
    return v.entries.bytes.empty();
}

inline bool serviceError(const ioswine::trust::detail::xw_value& error) {
    using namespace ioswine::trust::detail;
    xw_dict_iter it{};
    if (xw_dict_iter_init_v(&error, &it)) return false;
    bool domain = false, code = false;
    while (it.left) {
        const char* key;
        xw_value item;
        if (xw_dict_next(&it, &key, &item) != 1) return false;
        if (!std::strcmp(key, "domain")) domain = item.type == wire::string;
        if (!std::strcmp(key, "code")) code = item.type == wire::signedInt;
    }
    return domain && code;
}
} // namespace bootstrap

// Only checks the inline op 8 reply shape. A well-formed service error also
// passes, with result zero. Never infer acceptance from the return value.
inline bool validateReply(std::span<const uint8_t> body, int64_t* result = nullptr) {
    using namespace ioswine::trust::detail;
    if (result) *result = 0;
    xw_value root;
    xw_dict_iter it{};
    if (!bootstrap::dictionary(body, root) || !bootstrap::inlineValue(root) ||
        xw_dict_iter_init_v(&root, &it)) return false;
    int64_t status = 0;
    bool error = false;
    while (it.left) {
        const char* key;
        xw_value value;
        if (xw_dict_next(&it, &key, &value) != 1) return false;
        if (!std::strcmp(key, "result")) {
            if (value.type != wire::signedInt || value.i64 < 1 || value.i64 > 7) return false;
            status = value.i64;
        } else if (!std::strcmp(key, "error")) {
            if (!bootstrap::serviceError(value)) return false;
            error = true;
        }
    }
    if (error == bool(status)) return false;
    if (result) *result = status;
    return true;
}

// Only the daemon's bootstrap namespace may accept this XPC_CHECKIN. The
// caller validates the Mach reply right and absence of request descriptors.
inline bool checkIn(std::span<const uint8_t> body) {
    namespace wire = ioswine::xpc::detail;
    using namespace ioswine::trust::detail;
    xw_value root;
    constexpr const char* fields[] = {"name", "type", "handle", "flags"};
    constexpr char service[] = "com.apple.trustd";
    if (!bootstrap::dictionary(body, root) || root.count != std::size(fields)) return false;

    xw_dict_iter it{};
    if (xw_dict_iter_init_v(&root, &it)) return false;
    uint32_t seen = 0;
    while (it.left) {
        const char* key;
        xw_value value;
        if (xw_dict_next(&it, &key, &value) != 1) return false;
        auto field = field_index(key, fields, std::size(fields), &seen);
        if (field < 0) return false; // Unknown or duplicate key.
        if (field == 0) {
            if (value.type != wire::string || value.len != sizeof service ||
                std::memcmp(value.ptr, service, sizeof service)) return false;
        } else if (value.type != wire::unsignedInt || (field == 1 && value.u64 != 6) ||
                   (field == 2 && value.u64 != 0)) return false;
    }
    return true;
}

inline std::vector<uint8_t> checkInReply() {
    namespace wire = ioswine::xpc::detail;
    using Writer = ioswine::scene::detail::Writer;
    // XW_TYPE_MACH_RECV consumes one MOVE_RECEIVE descriptor in the envelope.
    constexpr auto machRecv = static_cast<wire::Type>(0x15000);
    std::vector<uint8_t> bytes;
    Writer writer{bytes};
    writer.word(wire::magic);
    writer.word(wire::version);
    writer.container({}, wire::dictionary, [](Writer& root) {
        root.integer("error", 0);
        root.entry("port", machRecv);
    });
    return bytes;
}

inline std::vector<uint8_t> domainInfo() {
    return ioswine::xpc::detail::writeReply({}, false, {}, {}, {});
}
} // namespace iuwp::trust
