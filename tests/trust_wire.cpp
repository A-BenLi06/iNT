// Synthetic Security.framework op 8 requests, following ioswine NetProbe's
// trust_request_test.c. Opaque marker bytes exercise copying, never trust.
#include "../third_party/ioswine/scene.hpp"
#include "../third_party/ioswine/trust_request.hpp"
#include "../src/trust_bootstrap.hpp"
#include "../src/trust_service.hpp"
#include <thread>
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

using namespace ioswine::trust;
using ioswine::scene::detail::Writer;
namespace wire = ioswine::xpc::detail;
using Bytes = std::vector<uint8_t>;
enum class Sample {
    tls, anchored, legacy, otherPolicy, unknownOption, duplicate, missingField,
    badUsage, partialExtension, changedExtension, unknownKey, tooManyCerts
};

constexpr int64_t cutoff = 1773446400000000000LL; // Unix nanoseconds

static Bytes request(Sample sample, wire::Type duration = wire::signedInt, uint64_t seconds = 86400) {
    Bytes bytes;
    Writer w{bytes};
    w.word(wire::magic);
    w.word(wire::version);
    auto marker = [](Writer& a) {
        a.entry({}, wire::data);
        a.word(3);
        a.word(0x00ccbbaa); // Three bytes and one pad byte.
    };
    w.container({}, wire::dictionary, [&](Writer& root) {
        root.unsignedInteger("operation", 8);
        root.array("certificates", [&](Writer& a) {
            marker(a);
            if (sample == Sample::tooManyCerts)
                for (unsigned i = 0; i < TRUST_MAX_CERTS; ++i) marker(a);
        });
        root.real("verifyDate", 800000000.25);
        root.boolean("keychainsAllowed", true);
        if (sample != Sample::missingField) root.unsignedInteger("attribution", 0);
        if (sample == Sample::anchored) {
            root.array("anchors", marker);
            root.boolean("anchorsOnly", true);
        }
        root.array("policies", [&](Writer& list) {
            list.array({}, [&](Writer& pair) {
                pair.text({}, sample == Sample::otherPolicy ? "sslClient" : "1.2.840.113635.100.1.3.1++sslServer");
                pair.container({}, wire::dictionary, [&](Writer& p) {
                    p.text("SSLHostname", "localhost");
                    if (sample == Sample::duplicate) p.text("SSLHostname", "other");
                    if (sample == Sample::unknownOption) p.boolean("UnknownPin", false);
                    p.boolean("ServerAuthEKU", true);
                    // Security emits both integer and floating-point CFNumbers
                    // for duration seconds. Only the cutoff uses an XPC date.
                    auto schedule = [&](const char* key, wire::Type type, uint64_t bits) {
                        p.array(key, [&](Writer& rules) {
                            rules.array({}, [&](Writer& rule) {
                                rule.entry({}, wire::date);
                                rule.wide(cutoff);
                                rule.entry({}, type);
                                rule.wide(bits);
                            });
                        });
                    };
                    schedule("SystemTrustValidityPeriod", duration, seconds);
                    schedule("OtherTrustValidityPeriod", wire::real, std::bit_cast<uint64_t>(172800.25));
                    p.array("SignatureHashAlgorithms", [](Writer& a) { a.text({}, "SignatureDigestSHA1"); });
                    p.array("ExtendedKeyUsage", [&](Writer& a) {
                        a.entry({}, wire::data);
                        a.word(0);
                        marker(a);
                    });
                    if (sample == Sample::anchored) p.boolean("NoNetworkAccess", true);
                    else p.array("KeyUsage", [&](Writer& a) {
                        a.integer({}, sample == Sample::badUsage ? 2 : 1);
                        a.integer({}, 0);
                    });
                    p.container("KeySize", wire::dictionary, [&](Writer& sizes) {
                        sizes.integer("42", 2048);
                        sizes.integer("73", 256);
                        if (sample == Sample::legacy) return;
                        sizes.integer("113", sample == Sample::changedExtension ? 5663 : 5664);
                        if (sample != Sample::partialExtension)
                            sizes.integer(sample == Sample::unknownKey ? "115" : "114", 5664);
                    });
                });
            });
        });
    });
    return bytes;
}

static trust_request decoded;

static bool rejected(std::span<const uint8_t> input, trust_decode expected) {
    std::memset(&decoded, 0xa5, sizeof decoded);
    auto status = trust_decode_request(input.data(), uint32_t(input.size()), &decoded);
    auto bytes = std::as_bytes(std::span{&decoded, 1});
    return status == expected && std::all_of(bytes.begin(), bytes.end(), [](auto b) { return b == std::byte{}; });
}

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

static Bytes dictionary(auto fill) {
    Bytes body;
    Writer w{body};
    w.word(wire::magic);
    w.word(wire::version);
    w.container({}, wire::dictionary, fill);
    return body;
}

static int checkReplies() {
    using iuwp::trust::validateReply;
    int64_t status = -1;
    auto result = [](int64_t value) {
        return dictionary([&](Writer& root) { root.integer("result", value); });
    };
    for (int i = 1; i <= 7; ++i) CHECK(validateReply(result(i), &status) && status == i);
    auto serviceError = [](Writer& root) {
        root.container("error", wire::dictionary, [](Writer& e) {
            e.text("domain", "NSOSStatusErrorDomain");
            e.integer("code", -4);
        });
    };
    CHECK(validateReply(dictionary(serviceError), &status) && status == 0);
    CHECK(!validateReply(dictionary([&](Writer& r) { serviceError(r); r.integer("result", 4); })));
    CHECK(!validateReply(dictionary([](Writer& r) { r.integer("result", 4); r.integer("result", 4); })));
    CHECK(!validateReply(dictionary([](Writer& r) { r.unsignedInteger("result", 4); })));
    CHECK(!validateReply(dictionary([](Writer& r) {
        r.container("error", wire::dictionary, [](Writer& e) { e.integer("code", -4); });
    })));
    CHECK(!validateReply(result(0)) && !validateReply(result(8)));
    CHECK(!validateReply(iuwp::trust::domainInfo()));
    CHECK(!validateReply(dictionary([](Writer& r) {
        r.integer("result", 4);
        r.array("chain", [](Writer& a) { a.entry({}, wire::machSend); });
    })));
    auto chain = [](unsigned length, bool include) {
        return dictionary([&](Writer& r) {
            r.integer("result", 5);
            r.array("chain", [&](Writer& a) {
                a.entry({}, wire::data);
                a.word(length);
                if (include) a.bytes.resize(a.bytes.size() + ((length + 3) & ~3u));
            });
        });
    };
    CHECK(validateReply(chain(16384, true), &status) && status == 5);
    CHECK(!validateReply(chain(16385, true), &status) && status == 0);
    CHECK(!validateReply(chain(16385, false)));
    auto body = result(4);
    for (size_t n = 0; n < body.size(); ++n) CHECK(!validateReply({body.data(), n}));
    for (size_t offset : {0, 4, 8, 12, 16}) {
        body[offset] ^= 1;
        CHECK(!validateReply(body));
        body[offset] ^= 1;
    }
    body.push_back(0);
    CHECK(!validateReply(body));
    return 0;
}

static int checkChannel() {
    iuwp::trust::Channel channel;
    CHECK(channel.send({}, 12, {}).empty());
    CHECK(channel.send(Bytes{1}, 0, {}).empty());
    std::thread worker([&] {
        bool ready = channel.receive();
        while (ready) {
            Bytes reply = channel.request;
            std::reverse(reply.begin(), reply.end());
            ready = channel.receive(std::move(reply));
        }
    });
    auto a = channel.send(Bytes{1, 2}, 12, {});
    auto other = channel.send(Bytes{3}, 13, {});
    auto b = channel.send(Bytes{4, 5}, 12, {});
    channel.close();
    worker.join();
    CHECK(a == Bytes({2, 1}) && other.empty() && b == Bytes({5, 4}));
    CHECK(channel.closed() && channel.send(Bytes{6}, 12, {}).empty());

    iuwp::trust::Channel cancelled;
    unsigned polls = 0;
    CHECK(cancelled.send(Bytes{7}, 12, [&] {return ++polls == 2;}).empty());
    CHECK(cancelled.closed() && !cancelled.receive() && !cancelled.receive(Bytes{7}));
    return 0;
}

int main() {
    if (auto error = checkChannel()) return error;
    for (auto sample : {Sample::tls, Sample::anchored, Sample::legacy}) {
        auto bytes = request(sample);
        CHECK(trust_decode_request(bytes.data(), uint32_t(bytes.size()), &decoded) == TRUST_APPLE_SSL_DECODED);
        std::fill(bytes.begin(), bytes.end(), 0); // The decoded request owns all fields.
        CHECK(!std::strcmp(decoded.reference_name, "localhost") && decoded.verify_date_cf == 800000000.25);
        CHECK(decoded.presented.count == 1 && decoded.presented.cert[0].size == 3 && decoded.der[2] == 0xcc);
        CHECK(decoded.rsa_min_bits == 2048 && decoded.ec_min_bits == 256);
        CHECK(decoded.hash_count == 1 && !std::strcmp(decoded.hash[0], "SignatureDigestSHA1"));
        CHECK(decoded.eku_count == 2 && !decoded.eku[0].size && decoded.eku[1].data[1] == 0xbb);
        CHECK(decoded.true_options & TRUST_OPTION(TR_SERVER_EKU));
        CHECK(decoded.system_periods.count == 1 && decoded.system_periods.entry[0].start_unix_ns == cutoff &&
              decoded.system_periods.entry[0].max_seconds == 86400.0);
        CHECK(decoded.other_periods.count == 1 && decoded.other_periods.entry[0].start_unix_ns == cutoff &&
              decoded.other_periods.entry[0].max_seconds == 172800.25);
        if (sample == Sample::anchored) {
            CHECK(decoded.has_anchors && decoded.has_anchors_only && decoded.anchors_only);
            CHECK(decoded.anchors.count == 1 && decoded.anchors.cert[0].offset == 3 && decoded.der_bytes == 6);
            CHECK(!decoded.key_usage_count && (decoded.true_options & TRUST_OPTION(TR_NO_NETWORK)));
        } else {
            CHECK(!decoded.has_anchors && !decoded.has_anchors_only && decoded.der_bytes == 3);
            CHECK(decoded.key_usage_count == 2 && decoded.key_usage[0] == 1 && decoded.key_usage[1] == 0);
        }
    }
    CHECK(rejected(request(Sample::otherPolicy), TRUST_UNSUPPORTED_POLICY));
    CHECK(rejected(request(Sample::badUsage), TRUST_UNSUPPORTED_POLICY));
    CHECK(rejected(request(Sample::unknownOption), TRUST_UNKNOWN_FIELD));
    CHECK(rejected(request(Sample::unknownKey), TRUST_UNKNOWN_FIELD));
    CHECK(rejected(request(Sample::changedExtension), TRUST_UNSUPPORTED_POLICY));
    CHECK(rejected(request(Sample::partialExtension), TRUST_BAD_FIELD));
    CHECK(rejected(request(Sample::duplicate), TRUST_BAD_FIELD));
    CHECK(rejected(request(Sample::missingField), TRUST_BAD_FIELD));
    CHECK(rejected(request(Sample::tooManyCerts), TRUST_LIMIT));
    constexpr uint64_t maxExact = uint64_t{1} << 53;
    auto boundary = request(Sample::tls, wire::signedInt, maxExact);
    CHECK(trust_decode_request(boundary.data(), uint32_t(boundary.size()), &decoded) == TRUST_APPLE_SSL_DECODED);
    CHECK(decoded.system_periods.entry[0].max_seconds == double(maxExact));
    for (auto n : {uint64_t{0}, uint64_t(-1), maxExact + 1, uint64_t(INT64_MAX)})
        CHECK(rejected(request(Sample::tls, wire::signedInt, n), TRUST_BAD_FIELD));
    for (double n : {0.0, -1.5, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
        CHECK(rejected(request(Sample::tls, wire::real, std::bit_cast<uint64_t>(n)), TRUST_BAD_FIELD));
    for (auto type : {wire::unsignedInt, wire::date})
        CHECK(rejected(request(Sample::tls, type), TRUST_BAD_FIELD));
    auto bytes = request(Sample::tls);
    for (size_t n = 0; n < bytes.size(); ++n)
        CHECK(rejected({bytes.data(), n}, TRUST_BAD_WIRE));
    bytes.push_back(0);
    CHECK(rejected(bytes, TRUST_BAD_WIRE));
    bytes.resize(TRUST_MAX_WIRE + 1);
    CHECK(rejected(bytes, TRUST_LIMIT));

    auto registration = [](auto flags, std::string_view service = "com.apple.trustd",
                           uint64_t type = 6, uint64_t handle = 0) {
        return dictionary([&](Writer& root) {
            root.unsignedInteger("handle", handle);
            flags(root);
            root.text("name", service);
            root.unsignedInteger("type", type);
        });
    };
    auto flags = [](Writer& root) { root.unsignedInteger("flags", UINT64_MAX); };
    using iuwp::trust::checkIn;
    bytes = registration(flags);
    CHECK(bytes.size() == 116 && checkIn(bytes));
    CHECK(!checkIn(registration(flags, "com.apple.trustd.agent")));
    CHECK(!checkIn(registration(flags, "com.apple.trustd", 7)));
    CHECK(!checkIn(registration(flags, "com.apple.trustd", 6, 1)));
    CHECK(!checkIn(registration([](Writer&) {})));
    CHECK(!checkIn(registration([](Writer& r) { r.integer("flags", 0); })));
    CHECK(!checkIn(registration([](Writer& r) { r.unsignedInteger("type", 6); })));
    CHECK(!checkIn(registration([](Writer& r) { r.unsignedInteger("other", 0); })));
    for (size_t n = 0; n < bytes.size(); ++n) CHECK(!checkIn({bytes.data(), n}));
    bytes.push_back(0);
    CHECK(!checkIn(bytes));

    // Literal CPX@ v5 words, independent of the encoder. A Mach receive
    // slot has no inline payload or descriptor index.
    constexpr uint32_t reply[]{0x40585043, 5, 0xf000, 36, 2,
                               0x6f727265, 0x72, 0x3000, 0, 0, 0x74726f70, 0, 0x15000};
    bytes = iuwp::trust::checkInReply();
    CHECK(bytes.size() == sizeof reply && !std::memcmp(bytes.data(), reply, sizeof reply));
    constexpr uint32_t empty[]{0x40585043, 5, 0xf000, 4, 0};
    bytes = iuwp::trust::domainInfo();
    CHECK(bytes.size() == sizeof empty && !std::memcmp(bytes.data(), empty, sizeof empty));
    return checkReplies();
}
