// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// XPC operation and DER readers adapted from ioswine 6abc931e secitem.c.
#pragma once
#include "trust_bootstrap.hpp"
#include <algorithm>
#include <cstdio>
#include <map>

namespace iuwp::secitem {
using Bytes = std::span<const uint8_t>;
using Buffer = std::vector<uint8_t>;
enum : uint8_t { boolean = 1, integer = 2, data = 4, string = 12, sequence = 48, set = 49 };
enum : int { parameter = -50, notFound = -25300, duplicate = -25299, full = -108, unimplemented = -4 };
inline constexpr size_t inlineLimit = 16384, replyLimit = inlineLimit + 160;

inline bool take(Bytes& in, uint8_t type, Bytes& body) {
    if (in.size() < 2 || in[0] != type) return false;
    size_t offset = 2, size = in[1];
    if (size >= 128) {
        auto octets = size - 128;
        if (!octets || octets > 4 || octets > in.size() - offset || !in[offset]) return false;
        size = 0;
        while (octets--) size = (size << 8) | in[offset++];
        if (size < 128) return false;
    }
    if (size > in.size() - offset) return false;
    body = in.subspan(offset, size);
    in = in.subspan(offset + size);
    return true;
}

inline std::string_view text(Bytes bytes) {
    return bytes.empty() ? std::string_view{} :
        std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

inline Bytes bytes(std::string_view text) {
    return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
}

struct Value {
    uint8_t type;
    Bytes body;
};
using Fields = std::map<std::string_view, Value, std::less<>>;

inline bool fields(Bytes input, Fields& out) {
    Bytes dictionary;
    if (input.size() > inlineLimit || !take(input, set, dictionary) || !input.empty()) return false;
    while (!dictionary.empty()) {
        if (out.size() >= 64) return false;
        Bytes pair, key, value;
        if (!take(dictionary, sequence, pair) || !take(pair, string, key) || key.empty() ||
            key.size() > 64 || pair.empty()) return false;
        auto type = pair[0];
        if (!take(pair, type, value) || !pair.empty() ||
            (type == boolean && (value.size() != 1 || (value[0] != 0 && value[0] != 1 && value[0] != 255))) ||
            !out.emplace(text(key), Value{type, value}).second) return false;
    }
    return true;
}

inline void append(Buffer& out, uint8_t type, Bytes value) {
    out.push_back(type);
    if (value.size() < 128) out.push_back(uint8_t(value.size()));
    else {
        unsigned octets = value.size() <= 255 ? 1 : 2;
        out.push_back(uint8_t(128 + octets));
        while (octets) out.push_back(uint8_t(value.size() >> (8 * --octets)));
    }
    out.insert(out.end(), value.begin(), value.end());
}

inline Buffer attributes(std::string_view account, std::string_view service, const Bytes* secret) {
    std::vector<Buffer> entries;
    const auto entry = [&](std::string_view key, uint8_t type, Bytes input) {
        Buffer pair;
        append(pair, string, bytes(key));
        append(pair, type, input);
        append(entries.emplace_back(), sequence, pair);
    };
    entry("class", string, bytes("genp"));
    entry("acct", string, bytes(account));
    entry("svce", string, bytes(service));
    if (secret) entry("v_Data", data, *secret);
    // DER SET sorts complete encoded entries, not their key strings.
    std::sort(entries.begin(), entries.end());
    Buffer body, result;
    for (auto& pair : entries) body.insert(body.end(), pair.begin(), pair.end());
    append(result, set, body);
    return result;
}

inline Buffer response(int status, Bytes value = {}) {
    namespace wire = ioswine::xpc::detail;
    Buffer body;
    ioswine::scene::detail::Writer writer{body};
    writer.word(wire::magic);
    writer.word(wire::version);
    writer.container({}, wire::dictionary, [&](auto& root) {
        if (status) {
            // Security requires a serialized CFError, not an integer status.
            root.container("error", wire::dictionary, [&](auto& err) {
                err.text("domain", "NSOSStatusErrorDomain");
                err.integer("code", status);
            });
        } else if (!value.empty()) {
            root.entry("status", wire::data);
            root.word(uint32_t(value.size()));
            body.insert(body.end(), value.begin(), value.end());
            while (body.size() % 4) body.push_back(0);
        }
    });
    return body;
}

class Store {
    static constexpr size_t itemLimit = 128, secretLimit = 12000, nameLimit = 1024;
    enum Op { add, copy, update, erase };
    std::map<std::pair<std::string, std::string>, Buffer> passwords;

    static void wipe(Buffer& bytes) {
        if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
    }
    static bool validText(Bytes value) {
        if (value.size() > nameLimit) return false;
        return value.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            reinterpret_cast<const char*>(value.data()), int(value.size()), nullptr, 0) != 0;
    }
    static const Value* get(const Fields& values, std::string_view key) {
        auto it = values.find(key);
        return it == values.end() ? nullptr : &it->second;
    }
    static bool flag(Value value) { return value.type == boolean && value.body[0]; }

    Buffer identity(unsigned op, const Fields& query, bool trace) const {
        if (op != copy) return response(unimplemented);
        // An identity store is not provisioned in this per-launch backend.
        // A supported query is therefore empty even when a policy is given.
        for (const auto& [key, value] : query) {
            if (key == "class" || (key == "r_Ref" && flag(value)) ||
                (key == "nleg" && value.type == boolean) ||
                (key == "m_Limit" && value.type == string && text(value.body) == "m_LimitOne")) continue;
            if (key == "m_Policy" && (value.type == sequence || value.type == set) &&
                !value.body.empty() && value.body.size() <= 4096) {
                Bytes policy = value.body, item;
                while (!policy.empty() && take(policy, policy.front(), item)) {}
                if (policy.empty()) continue;
            }
            if (trace) std::fprintf(stderr, " secitem invalid identity field type=%x", value.type);
            return response(parameter);
        }
        if (trace) std::fprintf(stderr, " secitem identity status=%d", notFound);
        return response(notFound);
    }

    Buffer password(unsigned op, const Fields& query, const Fields& changes) {
        const auto* account = get(query, "acct");
        const auto* service = get(query, "svce");
        if (!account || !service || account->type != string || service->type != string ||
            !validText(account->body) || !validText(service->body)) return response(parameter);
        const Value* secret = nullptr;
        bool returnData = false, returnAttrs = false;
        for (const auto& [key, value] : query) {
            if (key == "class" || key == "acct" || key == "svce" ||
                (key == "nleg" && value.type == boolean)) continue;
            if (key == "v_Data" && op == add && value.type == data) secret = &value;
            else if (key == "r_Data" && op == copy && value.type == boolean) returnData = flag(value);
            else if (key == "r_Attributes" && op == copy && value.type == boolean) returnAttrs = flag(value);
            else if (key != "m_Limit" || op != copy || value.type != string ||
                     text(value.body) != "m_LimitOne") return response(parameter);
        }
        if (op == update) {
            secret = get(changes, "v_Data");
            if (!secret || secret->type != data || changes.size() != 1) return response(parameter);
        }
        if (op == add && !secret) return response(parameter);
        if (secret && secret->body.size() > secretLimit) return response(parameter);
        std::pair key{std::string(text(account->body)), std::string(text(service->body))};
        auto it = passwords.find(key);
        if (op == add) {
            if (it != passwords.end()) return response(duplicate);
            if (passwords.size() >= itemLimit) return response(full);
            passwords.emplace(std::move(key), Buffer(secret->body.begin(), secret->body.end()));
            return response(0);
        }
        if (it == passwords.end()) return response(notFound);
        if (op == copy) {
            Buffer result;
            Bytes value = it->second;
            if (returnAttrs) result = attributes(it->first.first, it->first.second, returnData ? &value : nullptr);
            else if (returnData) append(result, data, value);
            return response(0, result);
        }
        if (op == update) {
            Buffer replacement(secret->body.begin(), secret->body.end());
            wipe(it->second);
            it->second = std::move(replacement);
        } else {
            wipe(it->second);
            passwords.erase(it);
        }
        return response(0);
    }
public:
    ~Store() {
        for (auto& [key, value] : passwords) wipe(value);
    }
    Buffer dispatch(Bytes payload, bool trace) {
        using namespace ioswine::trust::detail;
        xw_value root;
        xw_dict_iter it;
        if (!trust::bootstrap::dictionary(payload, root) || !trust::bootstrap::inlineValue(root) ||
            xw_dict_iter_init_v(&root, &it)) return response(parameter);
        unsigned op = 4;
        bool hasQuery = false, hasChanges = false;
        Fields query, changes;
        for (const char* key; it.left;) {
            xw_value value;
            if (xw_dict_next(&it, &key, &value) != 1) return response(parameter);
            auto name = std::string_view(key);
            if (name == "operation" && op == 4 && value.type == wire::unsignedInt && value.u64 < 4)
                op = unsigned(value.u64);
            else if (name == "query" && !hasQuery && value.type == wire::data &&
                     fields({value.ptr, value.len}, query))
                hasQuery = true;
            else if (name == "attributesToUpdate" && !hasChanges && value.type == wire::data &&
                     fields({value.ptr, value.len}, changes))
                hasChanges = true;
            else return response(parameter);
        }
        if (op >= 4 || !hasQuery || hasChanges != (op == update)) return response(parameter);
        const auto* cls = get(query, "class");
        if (!cls) return response(unimplemented); // No value-reference import backend.
        if (cls->type != string) return response(parameter);
        if (trace) std::fprintf(stderr, " secitem op=%u", op);
        if (text(cls->body) == "idnt") return identity(op, query, trace);
        if (text(cls->body) == "genp") return password(op, query, changes);
        return response(unimplemented);
    }
};
}
