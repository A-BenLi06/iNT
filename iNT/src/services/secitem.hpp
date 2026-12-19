// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// XPC operation and DER readers adapted from ioswine 6abc931e secitem.c.
#pragma once
#include "trust_bootstrap.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <optional>
#include <wincrypt.h>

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

inline void wipe(Buffer& bytes) {
    if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
}

inline Buffer encodeAttributes(const Fields& fields) {
    std::vector<Buffer> entries;
    for (const auto& [key, value] : fields) {
        Buffer pair;
        append(pair, string, bytes(key));
        append(pair, value.type, value.body);
        append(entries.emplace_back(), sequence, pair);
        wipe(pair);
    }
    // DER SET sorts complete encoded entries, not their key strings.
    std::sort(entries.begin(), entries.end());
    Buffer body, result;
    for (auto& pair : entries) {
        body.insert(body.end(), pair.begin(), pair.end());
        wipe(pair);
    }
    append(result, set, body);
    wipe(body);
    return result;
}

inline Buffer attributes(std::string_view account, std::string_view service, const Bytes* secret) {
    Fields fields{{"class", {string, bytes("genp")}}, {"acct", {string, bytes(account)}},
                  {"svce", {string, bytes(service)}}};
    if (secret) fields.emplace("v_Data", Value{data, *secret});
    return encodeAttributes(fields);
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
    using KeyLabel = std::array<uint8_t, 20>;
    struct Certificate {
        KeyLabel key;
        Buffer der;
    };
    std::map<std::pair<Buffer, Buffer>, Certificate> certificates;
    std::map<KeyLabel, Buffer> privateKeys;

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

    static bool positiveInteger(Bytes& sequence, Bytes& value) {
        if (!take(sequence, integer, value) || value.empty() || (value.front() & 0x80)) return false;
        if (value.front()) return true;
        if (value.size() < 2 || !(value[1] & 0x80)) return false;
        value = value.subspan(1);
        return true;
    }

    struct RsaPublic {
        Bytes modulus, exponent;
    };
    static std::optional<RsaPublic> privateKeyPublic(Bytes der) {
        RsaPublic key;
        Bytes body, version, parameter;
        if (!take(der, sequence, body) || !der.empty() || !take(body, integer, version) ||
            version.size() != 1 || version[0] || !positiveInteger(body, key.modulus) ||
            !positiveInteger(body, key.exponent)) return {};
        // Two-prime PKCS#1 is the software key format in this slice.
        for (unsigned i = 0; i < 6; ++i)
            if (!positiveInteger(body, parameter)) return {};
        if (!body.empty()) return {};
        return key;
    }

    static bool certificateMatches(Bytes der, const std::optional<RsaPublic>& expected = {}) {
        auto cert = CertCreateCertificateContext(X509_ASN_ENCODING, der.data(), DWORD(der.size()));
        if (!cert) return false;
        const auto& key = cert->pCertInfo->SubjectPublicKeyInfo;
        Bytes payload{key.PublicKey.pbData, key.PublicKey.cbData}, body;
        RsaPublic actual;
        bool matched = !std::strcmp(key.Algorithm.pszObjId, szOID_RSA_RSA) && !key.PublicKey.cUnusedBits &&
            take(payload, sequence, body) && payload.empty() && positiveInteger(body, actual.modulus) &&
            positiveInteger(body, actual.exponent) && body.empty() &&
            (!expected || (std::ranges::equal(expected->modulus, actual.modulus) &&
                           std::ranges::equal(expected->exponent, actual.exponent)));
        CertFreeCertificateContext(cert);
        return matched;
    }

    Buffer addIdentityPart(const Fields& query, bool isCert) {
        const auto* der = get(query, "v_Data");
        const auto* label = get(query, isCert ? "pkhh" : "klbl");
        if (!der || der->type != data || der->body.empty() || der->body.size() > secretLimit ||
            !label || label->type != data || label->body.size() != KeyLabel{}.size()) return response(parameter);
        KeyLabel digest;
        std::copy(label->body.begin(), label->body.end(), digest.begin());
        for (const auto& [key, value] : query) {
            if (key == "class" || key == "v_Data" || key == (isCert ? "pkhh" : "klbl") ||
                (key == "nleg" && value.type == boolean) ||
                (key == "r_PersistentRef" && value.type == boolean && !flag(value))) continue;
            if (isCert) {
                if ((key == "cenc" || key == "ctyp") && value.type == integer) continue;
                if ((key == "issr" || key == "slnr" || key == "subj" || key == "skid") && value.type == data) continue;
                if (key == "labl" && value.type == string && validText(value.body)) continue;
            } else {
                if ((key == "bsiz" || key == "esiz") && value.type == integer) continue;
                if (key == "type" && value.type == string && text(value.body) == "42") continue; // RSA
                if (key == "kcls" && value.type == string && text(value.body) == "1") continue; // private key
                constexpr std::string_view properties[]{"asen", "decr", "drve", "encr", "extr", "modi",
                    "next", "perm", "priv", "sens", "sign", "snrc", "unwp", "vrfy", "vyrc", "wrap"};
                if (value.type == boolean && std::ranges::find(properties, key) != std::end(properties)) continue;
            }
            return response(unimplemented);
        }
        if (isCert) {
            auto issuer = get(query, "issr"), serial = get(query, "slnr");
            if (!issuer || !serial || issuer->body.empty() || serial->body.empty() ||
                !certificateMatches(der->body)) return response(parameter);
            std::pair id{Buffer(issuer->body.begin(), issuer->body.end()),
                         Buffer(serial->body.begin(), serial->body.end())};
            if (certificates.contains(id)) return response(duplicate);
            if (certificates.size() >= itemLimit) return response(full);
            certificates.emplace(std::move(id), Certificate{digest, {der->body.begin(), der->body.end()}});
        } else {
            if (!get(query, "type") || !get(query, "kcls") || !privateKeyPublic(der->body)) return response(parameter);
            if (privateKeys.contains(digest)) return response(duplicate);
            if (privateKeys.size() >= itemLimit) return response(full);
            privateKeys.try_emplace(digest, der->body.begin(), der->body.end());
        }
        return response(0);
    }

    Buffer identity(unsigned op, const Fields& query, bool trace) const {
        if (op != copy) return response(unimplemented);
        bool returnRef = false, hasPolicy = false;
        for (const auto& [key, value] : query) {
            if (key == "r_Ref" && value.type == boolean) { returnRef = flag(value); continue; }
            if (key == "class" || (key == "nleg" && value.type == boolean) ||
                (key == "m_Limit" && value.type == string && text(value.body) == "m_LimitOne")) continue;
            if (key == "m_Policy" && (value.type == sequence || value.type == set) &&
                !value.body.empty() && value.body.size() <= 4096) {
                Bytes policy = value.body, item;
                while (!policy.empty() && take(policy, policy.front(), item)) {}
                if (policy.empty()) { hasPolicy = true; continue; }
            }
            if (trace) std::fprintf(stderr, " secitem invalid identity field type=%x", value.type);
            return response(parameter);
        }
        for (const auto& [id, certificate] : certificates) {
            auto key = privateKeys.find(certificate.key);
            if (key == privateKeys.end()) continue;
            auto publicKey = privateKeyPublic(key->second);
            if (!publicKey || !certificateMatches(certificate.der, publicKey)) continue;
            // Policy filtering must be performed before returning a pair.
            if (hasPolicy) return response(unimplemented);
            if (!returnRef) return response(0);
            auto encoded = encodeAttributes({{"class", {string, bytes("idnt")}},
                                               {"certdata", {data, certificate.der}},
                                               {"kcls", {string, bytes("1")}},
                                               {"type", {string, bytes("42")}},
                                               {"v_Data", {data, key->second}}});
            auto result = response(0, encoded);
            wipe(encoded);
            return result;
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
        for (auto& [key, value] : privateKeys) wipe(value);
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
        if (op == add && text(cls->body) == "cert") return addIdentityPart(query, true);
        if (op == add && text(cls->body) == "keys") return addIdentityPart(query, false);
        return response(unimplemented);
    }
};
}
