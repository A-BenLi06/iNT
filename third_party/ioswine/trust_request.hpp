// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/trust_request.{h,c}
// and the inline reader in libsystem_kernel/src/xpcwire.c.
#pragma once
#include "xpcwire.hpp"
#include <bit>
#include <cmath>
#include <iterator>

namespace ioswine::trust {
inline constexpr unsigned TRUST_MAX_WIRE = 128u * 1024u, TRUST_MAX_DER = 32u * 1024u;
inline constexpr unsigned TRUST_MAX_CERTS = 16, TRUST_MAX_LIST = 8;

struct trust_der { uint32_t offset, size; }; /* Within der[] below. */
struct trust_chain { unsigned count; struct trust_der cert[TRUST_MAX_CERTS]; };
struct trust_bytes { unsigned size; uint8_t data[32]; };
struct trust_period { int64_t start_unix_ns; double max_seconds; };
struct trust_periods { unsigned count; struct trust_period entry[TRUST_MAX_LIST]; };

enum trust_option {
    TR_HOSTNAME, TR_BASIC_CONSTRAINTS, TR_CRITICAL, TR_TEMPORAL, TR_SERVER_EKU,
    TR_WEAK_KEY, TR_WEAK_SIG, TR_UNPARSEABLE, TR_DUP_EXTENSION, TR_ID_LINKAGE,
    TR_NONEMPTY_SUBJECT, TR_BLACK_LEAF, TR_GRAY_LEAF, TR_SYSTEM_CT, TR_NO_NETWORK,
    TR_EKU_LIST, TR_HASH_LIST, TR_KEY_SIZE, TR_SYSTEM_PERIOD, TR_OTHER_PERIOD,
    TR_KEY_USAGE, TR_OPTION_COUNT
};
inline constexpr uint32_t TRUST_OPTION(unsigned i) { return uint32_t{1} << i; }

struct trust_request {
    struct trust_chain presented, anchors;
    int has_anchors, has_anchors_only, anchors_only, keychains_allowed;
    bool basic_x509;
    uint64_t attribution;
    double verify_date_cf;
    char reference_name[254]; /* DNS SAN or textual IP; still requires verifier validation. */
    uint32_t options, true_options; /* Distinguish false, true and absent. */
    unsigned eku_count, hash_count;
    struct trust_bytes eku[TRUST_MAX_LIST]; /* Raw OID contents; zero length is significant. */
    char hash[TRUST_MAX_LIST][32];
    int64_t rsa_min_bits, ec_min_bits;
    struct trust_periods system_periods, other_periods;
    uint32_t der_bytes;
    uint8_t der[TRUST_MAX_WIRE];
    /* Optional KeyUsage only on the observed TLS policy. Each entry is a
     * separate alternative; zero is meaningful, not a list terminator. */
    uint32_t key_usage_count, key_usage[2];
};

enum trust_decode {
    TRUST_BAD_WIRE = 1, TRUST_BAD_FIELD, TRUST_LIMIT, TRUST_UNKNOWN_FIELD,
    TRUST_UNSUPPORTED_POLICY, TRUST_APPLE_SSL_DECODED, TRUST_APPLE_BASIC_X509_DECODED
};

namespace detail {
namespace wire = ::ioswine::xpc::detail;
using wire::Reader;

// Borrow inline CPX bytes only while decoding. Validate the full tree before
// reading fields. Duplicate keys are field errors in the NetProbe decoder.
struct xw_value {
    uint32_t type{}, len{}, count{};
    int64_t i64{};
    uint64_t u64{};
    double dbl{};
    bool boolean{};
    const uint8_t *ptr{};
    Reader entries{};
};

inline bool scan(Reader& r, xw_value& v, unsigned depth = 0) {
    if (depth > 16 || !r.word(v.type)) return false;
    uint32_t low, high;
    switch (v.type) {
    case wire::nullValue: return true;
    case wire::boolean:
        if (!r.word(low)) return false;
        v.boolean = uint8_t(low) != 0; // Three bytes of padding.
        return true;
    case wire::signedInt: case wire::unsignedInt: case wire::date: case wire::real:
        if (!r.word(low) || !r.word(high)) return false;
        v.u64 = low | (uint64_t(high) << 32);
        v.i64 = std::bit_cast<int64_t>(v.u64);
        v.dbl = std::bit_cast<double>(v.u64);
        return true;
    case wire::uuid: return r.advance(16);
    case wire::string: {
        std::string_view text;
        if (!r.text(text)) return false;
        v.ptr = reinterpret_cast<const uint8_t*>(text.data());
        v.len = uint32_t(text.size() + 1);
        return true;
    }
    case wire::data:
        if (!r.word(v.len)) return false;
        v.ptr = r.bytes.data();
        return r.padded(v.len);
    case wire::array: case wire::dictionary: {
        uint32_t size;
        if (!r.word(size) || size > r.bytes.size()) return false;
        Reader nested{r.bytes.first(size)};
        if (!nested.word(v.count) || v.count > nested.bytes.size() / 4) return false;
        v.entries = nested;
        for (uint32_t i = 0; i < v.count; ++i) {
            std::string_view key;
            xw_value item;
            if (v.type == wire::dictionary && !nested.key(key)) return false;
            if (!scan(nested, item, depth + 1)) return false;
        }
        return nested.bytes.empty() && r.advance(size);
    }
    default: return false; // No Mach rights or out-of-line values.
    }
}

struct xw_dict_iter { Reader entries; uint32_t left; };
inline int xw_dict_iter_init_v(const xw_value *v, xw_dict_iter *it) {
    if (v->type != wire::dictionary) return -1;
    *it = {v->entries, v->count};
    return 0;
}
inline int xw_dict_next(xw_dict_iter *it, const char **key, xw_value *out) {
    if (!it->left) return 0;
    std::string_view name;
    if (!it->entries.key(name) || !scan(it->entries, *out)) return -1;
    *key = name.data();
    --it->left;
    return 1;
}
inline int xw_array_len_v(const xw_value *v, uint32_t *count) {
    if (v->type != wire::array) return -1;
    *count = v->count;
    return 0;
}
inline int xw_array_at_v(const xw_value *v, uint32_t index, xw_value *out) {
    if (v->type != wire::array || index >= v->count) return -1;
    auto entries = v->entries;
    for (uint32_t i = 0; i <= index; ++i) if (!scan(entries, *out)) return -1;
    return 0;
}

/* Known plain SSL options from the pinned client. New options do not inherit
 * the semantics of an existing option just because their wire types match. */
inline constexpr const char *option_names[] = {
    "SSLHostname", "BasicConstraints", "CriticalExtensions",
    "TemporalValidity", "ServerAuthEKU", "WeakKeySize",
    "WeakSignature", "UnparseableExtension", "DuplicateExtension",
    "IdLinkage", "NonEmptySubject", "BlackListedLeaf",
    "GrayListedLeaf", "SystemTrustedCTRequired", "NoNetworkAccess",
    "ExtendedKeyUsage", "SignatureHashAlgorithms", "KeySize",
    "SystemTrustValidityPeriod", "OtherTrustValidityPeriod",
    "KeyUsage"
};
static_assert(std::size(option_names) == TR_OPTION_COUNT);
static_assert(TR_OPTION_COUNT < 32, "option bitset width");

/* A field reader returns zero for success or an explicit decode error. */
inline int field_index(const char *key, const char *const *names, unsigned n, uint32_t *seen) {
    for (unsigned i = 0; i < n; i++) {
        const char *a = key, *b = names[i];
        while (*a && *a == *b) { a++; b++; }
        if (*a != *b) continue;
        if (*seen & TRUST_OPTION(i)) return -TRUST_BAD_FIELD;
        *seen |= TRUST_OPTION(i);
        return (int)i;
    }
    return -TRUST_UNKNOWN_FIELD;
}

inline int text_value(const xw_value *v, char *dest, size_t cap) {
    if (v->type != wire::string || v->len <= 1) return TRUST_BAD_FIELD;
    if (v->len > cap) return TRUST_LIMIT;
    std::memcpy(dest, v->ptr, v->len); /* xw rejects embedded and missing NULs. */
    return 0;
}

inline int certificates(const xw_value *v, struct trust_chain *list, struct trust_request *out) {
    uint32_t count;
    if (xw_array_len_v(v, &count) != 0) return TRUST_BAD_FIELD;
    if (count > TRUST_MAX_CERTS) return TRUST_LIMIT;
    for (uint32_t i = 0; i < count; i++) {
        xw_value item;
        if (xw_array_at_v(v, i, &item) != 0 || item.type != wire::data || !item.ptr || !item.len)
            return TRUST_BAD_FIELD;
        if (item.len > TRUST_MAX_DER || item.len > sizeof(out->der) - out->der_bytes) return TRUST_LIMIT;
        list->cert[i] = {out->der_bytes, item.len};
        std::memcpy(out->der + out->der_bytes, item.ptr, item.len);
        out->der_bytes += item.len;
    }
    list->count = count;
    return 0;
}

inline int periods(const xw_value *v, struct trust_periods *out) {
    uint32_t count;
    if (xw_array_len_v(v, &count) != 0 || !count) return TRUST_BAD_FIELD;
    if (count > TRUST_MAX_LIST) return TRUST_LIMIT;
    for (unsigned i = 0; i < count; i++) {
        xw_value pair, date, duration;
        uint32_t fields;
        if (xw_array_at_v(v, i, &pair) || xw_array_len_v(&pair, &fields) || fields != 2 ||
            xw_array_at_v(&pair, 0, &date) || date.type != wire::date ||
            xw_array_at_v(&pair, 1, &duration)) return TRUST_BAD_FIELD;
        // 24C69 also serializes integral durations as signed CFNumbers.
        if (duration.type == wire::signedInt && duration.i64 > 0 && duration.i64 <= (int64_t{1} << 53))
            duration.dbl = double(duration.i64);
        else if (duration.type != wire::real || !std::isfinite(duration.dbl) || duration.dbl <= 0)
            return TRUST_BAD_FIELD;
        out->entry[i] = {date.i64, duration.dbl};
    }
    out->count = count;
    return 0;
}

inline int key_sizes(const xw_value *v, struct trust_request *out) {
    // 42/73 are RSA and EC. iOS 27.3 adds two entries to the same TLS
    // policy. Decode only the captured tuple. The verifier must reject
    // keys outside its supported RSA/EC algorithms.
    const char *const names[] = {"42", "73", "113", "114"};
    xw_dict_iter it;
    if (xw_dict_iter_init_v(v, &it)) return TRUST_BAD_FIELD;
    const char *key;
    xw_value item;
    uint32_t seen = 0;
    int next;
    while ((next = xw_dict_next(&it, &key, &item)) == 1) {
        int idx = field_index(key, names, std::size(names), &seen);
        if (idx < 0) return -idx;
        if (item.type != wire::signedInt || item.i64 <= 0 || item.i64 > 65536) return TRUST_BAD_FIELD;
        if (idx == 0) out->rsa_min_bits = item.i64;
        else if (idx == 1) out->ec_min_bits = item.i64;
        else if (item.i64 != 5664) return TRUST_UNSUPPORTED_POLICY;
    }
    if (next || (seen != 3 && seen != 15)) return TRUST_BAD_FIELD;
    if (seen == 15 && (out->rsa_min_bits != 2048 || out->ec_min_bits != 256))
        return TRUST_UNSUPPORTED_POLICY;
    return 0;
}

inline int algorithms(const xw_value *v, int opt, struct trust_request *out) {
    uint32_t count;
    if (xw_array_len_v(v, &count) || !count) return TRUST_BAD_FIELD;
    if (count > TRUST_MAX_LIST) return TRUST_LIMIT;
    for (unsigned i = 0; i < count; i++) {
        xw_value item;
        if (xw_array_at_v(v, i, &item)) return TRUST_BAD_FIELD;
        if (opt == TR_HASH_LIST) {
            int rc = text_value(&item, out->hash[i], sizeof(out->hash[i]));
            if (rc) return rc;
        } else {
            if (item.type != wire::data || !item.ptr) return TRUST_BAD_FIELD;
            if (item.len > sizeof(out->eku[i].data)) return TRUST_LIMIT;
            out->eku[i].size = item.len;
            std::memcpy(out->eku[i].data, item.ptr, item.len);
        }
    }
    if (opt == TR_HASH_LIST) out->hash_count = count;
    else out->eku_count = count;
    return 0;
}

inline int policy(const xw_value *v, struct trust_request *out) {
    static const char server_id[] = "1.2.840.113635.100.1.3.1++sslServer";
    static const char basic_id[] = "1.2.840.113635.100.1.2++basicX509";
    xw_value pair, id, dict;
    uint32_t count;
    if (xw_array_len_v(v, &count)) return TRUST_BAD_FIELD;
    if (count != 1) return TRUST_UNSUPPORTED_POLICY;
    if (xw_array_at_v(v, 0, &pair) || xw_array_len_v(&pair, &count) || count != 2 ||
        xw_array_at_v(&pair, 0, &id) || id.type != wire::string) return TRUST_BAD_FIELD;
    out->basic_x509 = id.len == sizeof(basic_id) && !std::memcmp(id.ptr, basic_id, sizeof(basic_id));
    if (!out->basic_x509 && (id.len != sizeof(server_id) || std::memcmp(id.ptr, server_id, sizeof(server_id))))
        return TRUST_UNSUPPORTED_POLICY;
    xw_dict_iter it;
    if (xw_array_at_v(&pair, 1, &dict) || xw_dict_iter_init_v(&dict, &it)) return TRUST_BAD_FIELD;
    xw_value val;
    const char *key;
    int next;
    while ((next = xw_dict_next(&it, &key, &val)) == 1) {
        int idx = field_index(key, option_names, TR_OPTION_COUNT, &out->options);
        if (idx < 0) return -idx;
        int rc = 0;
        switch (idx) {
        case TR_HOSTNAME: rc = text_value(&val, out->reference_name, sizeof(out->reference_name)); break;
        case TR_SYSTEM_PERIOD: rc = periods(&val, &out->system_periods); break;
        case TR_OTHER_PERIOD: rc = periods(&val, &out->other_periods); break;
        case TR_KEY_SIZE: rc = key_sizes(&val, out); break;
        case TR_KEY_USAGE: {
            /* SecPolicyCreateSSLWithKeyUsage appends [negotiated KU, 0].
             * Only the 23G90 BoringSSL generator's nonzero masks are in scope. */
            xw_value usage, no_usage;
            if (xw_array_len_v(&val, &count) || count != 2 || xw_array_at_v(&val, 0, &usage) ||
                xw_array_at_v(&val, 1, &no_usage) || usage.type != wire::signedInt ||
                no_usage.type != wire::signedInt) return TRUST_BAD_FIELD;
            if ((usage.i64 != 1 && usage.i64 != 4) || no_usage.i64 != 0) return TRUST_UNSUPPORTED_POLICY;
            out->key_usage_count = 2;
            out->key_usage[0] = (uint32_t)usage.i64;
            out->key_usage[1] = (uint32_t)no_usage.i64;
            break;
        }
        case TR_EKU_LIST: case TR_HASH_LIST: rc = algorithms(&val, idx, out); break;
        default:
            if (val.type != wire::boolean) return TRUST_BAD_FIELD;
            if (val.boolean) out->true_options |= TRUST_OPTION(idx);
        }
        if (rc) return rc;
    }
    if (next) return TRUST_BAD_FIELD;
    if (!out->basic_x509) return out->options & TRUST_OPTION(TR_HOSTNAME) ? 0 : TRUST_BAD_FIELD;
    // SecPolicyCreateBasicX509 sets these checks for offline chain building.
    constexpr auto basic_checks = TRUST_OPTION(TR_BASIC_CONSTRAINTS) | TRUST_OPTION(TR_CRITICAL) |
        TRUST_OPTION(TR_TEMPORAL) | TRUST_OPTION(TR_WEAK_KEY) | TRUST_OPTION(TR_WEAK_SIG) |
        TRUST_OPTION(TR_UNPARSEABLE) | TRUST_OPTION(TR_DUP_EXTENSION) | TRUST_OPTION(TR_ID_LINKAGE) |
        TRUST_OPTION(TR_NONEMPTY_SUBJECT) | TRUST_OPTION(TR_BLACK_LEAF) | TRUST_OPTION(TR_GRAY_LEAF) |
        TRUST_OPTION(TR_NO_NETWORK);
    return out->options == basic_checks && out->true_options == basic_checks ? 0 : TRUST_UNSUPPORTED_POLICY;
}

inline int fields(const xw_value *r, struct trust_request *out) {
    enum { OP, CERTS, POLICIES, DATE, KEYCHAINS, ATTR, ANCHORS, ONLY };
    const char *const keys[] = {"operation", "certificates", "policies", "verifyDate", "keychainsAllowed",
                                "attribution", "anchors", "anchorsOnly"};
    xw_dict_iter it;
    if (xw_dict_iter_init_v(r, &it)) return TRUST_BAD_FIELD;
    const char *key;
    xw_value val;
    uint32_t seen = 0;
    int next;
    while ((next = xw_dict_next(&it, &key, &val)) == 1) {
        int idx = field_index(key, keys, sizeof(keys) / sizeof(*keys), &seen);
        if (idx < 0) return -idx;
        int rc = 0;
        switch (idx) {
        case OP:
            if (val.type != wire::unsignedInt) return TRUST_BAD_FIELD;
            if (val.u64 != 8) return TRUST_UNSUPPORTED_POLICY;
            break;
        case CERTS: rc = certificates(&val, &out->presented, out); break;
        case POLICIES: rc = policy(&val, out); break;
        case DATE:
            /* Same 1970..2099 range as the independent serverAuth worker.
             * The ordered comparisons also reject both infinities and NaN. */
            if (val.type != wire::real || !(val.dbl >= -978307200.0 && val.dbl < 3124137600.0)) return TRUST_BAD_FIELD;
            out->verify_date_cf = val.dbl;
            break;
        case KEYCHAINS:
            if (val.type != wire::boolean) return TRUST_BAD_FIELD;
            out->keychains_allowed = val.boolean; break;
        case ATTR:
            if (val.type != wire::unsignedInt) return TRUST_BAD_FIELD;
            out->attribution = val.u64; break;
        case ANCHORS: out->has_anchors = 1; rc = certificates(&val, &out->anchors, out); break;
        case ONLY:
            if (val.type != wire::boolean) return TRUST_BAD_FIELD;
            out->has_anchors_only = 1; out->anchors_only = val.boolean; break;
        }
        if (rc) return rc;
    }
    uint32_t required = TRUST_OPTION(ANCHORS) - 1; /* first six fields */
    if (next || (seen & required) != required || !out->presented.count ||
        (out->anchors_only && !out->has_anchors)) return TRUST_BAD_FIELD;
    return 0;
}
} // namespace detail

// Pass only the inline CPX@ body. The caller owns a disjoint output buffer
// (over 128 KiB). A decoded status identifies the caller's declared policy.
// The verifier must independently enforce certificate and policy checks.
inline trust_decode trust_decode_request(const uint8_t *body, uint32_t size, trust_request *out) {
    if (!out) return TRUST_BAD_FIELD;
    std::memset(out, 0, sizeof(*out));
    if (size > TRUST_MAX_WIRE) return TRUST_LIMIT;
    if (!body) return TRUST_BAD_WIRE;
    detail::Reader reader{{body, size}};
    uint32_t magic, version;
    detail::xw_value root;
    if (!reader.word(magic) || magic != detail::wire::magic ||
        !reader.word(version) || version != detail::wire::version ||
        !detail::scan(reader, root) || !reader.bytes.empty() ||
        (root.type != detail::wire::dictionary && root.type != detail::wire::array)) return TRUST_BAD_WIRE;
    int rc = detail::fields(&root, out);
    if (!rc) return out->basic_x509 ? TRUST_APPLE_BASIC_X509_DECODED : TRUST_APPLE_SSL_DECODED;
    std::memset(out, 0, sizeof(*out));
    return static_cast<trust_decode>(rc);
}
} // namespace ioswine::trust
