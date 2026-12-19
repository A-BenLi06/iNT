#include "trust_fixture.hpp"
#include "../src/services/trust_bootstrap.hpp"
#include "../src/services/trust_service.hpp"
#include <thread>
#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

using namespace ioswine::trust;
using namespace trust_fixture;

static trust_request decoded;

static bool rejected(std::span<const uint8_t> input, trust_decode expected) {
    std::memset(&decoded, 0xa5, sizeof decoded);
    auto status = trust_decode_request(input.data(), uint32_t(input.size()), &decoded);
    auto bytes = std::as_bytes(std::span{&decoded, 1});
    return status == expected && std::all_of(bytes.begin(), bytes.end(), [](auto b) { return b == std::byte{}; });
}

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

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
    CHECK(!validateReply(iuwp::launchd::domainInfo()));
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
    using Channel = iuwp::trust::Channel;
    using namespace std::chrono;
    auto until = steady_clock::now() + seconds(5);
    Channel channel;
    CHECK(!channel.submit({}, 12, until));
    CHECK(!channel.submit(Bytes{1}, 0, until));
    CHECK(!channel.submit(Bytes(Channel::maxBytes + 1), 12, until));
    // The client can fill the queue before a daemon has even started.
    for (unsigned i = 1; i <= Channel::limit; ++i)
        CHECK(channel.submit(Bytes{uint8_t(i), 42}, 12, until) == i);
    CHECK(!channel.submit(Bytes{7}, 12, until) && !channel.take(1));
    std::thread worker([&] {
        bool ready = channel.receive();
        while (ready) {
            Bytes reply = channel.request;
            std::reverse(reply.begin(), reply.end());
            ready = channel.receive(std::move(reply));
        }
    });
    bool ok = true;
    for (unsigned i = 1; i <= Channel::limit + 1; ++i) {
        channel.waitUntil(until);
        auto data = channel.take(i);
        ok &= data && *data == Bytes({42, uint8_t(i)});
        if (i == 1) {
            ok &= !channel.submit(Bytes{3}, 13, until);
            ok &= channel.submit(Bytes{uint8_t(Channel::limit + 1), 42}, 12, until) == Channel::limit + 1;
        }
    }
    channel.close();
    worker.join();
    CHECK(ok && channel.closed() && !channel.submit(Bytes{6}, 12, until));

    Channel expired;
    CHECK(expired.submit(Bytes{7}, 12, steady_clock::now()) == 1);
    auto failure = expired.take(1);
    CHECK(failure && failure->empty() && expired.closed() && !expired.receive());
    // A slow queue can expire a later request while the application has
    // not drained an earlier on-time reply. Only the former must fail.
    Channel backlog;
    CHECK(backlog.submit(Bytes{1}, 12, until) == 1);
    CHECK(backlog.submit(Bytes{2}, 12, steady_clock::now()) == 2);
    CHECK(backlog.receive() && !backlog.receive(Bytes{9}) && backlog.closed());
    auto ready = backlog.take(1);
    CHECK(ready && *ready == Bytes{9});
    failure = backlog.take(2);
    CHECK(failure && failure->empty() && !backlog.submit(Bytes{3}, 12, until));
    Channel cancelled;
    CHECK(cancelled.submit(Bytes{1}, 12, until) == 1 && cancelled.receive());
    cancelled.close();
    CHECK(!cancelled.receive(Bytes{7}));
    failure = cancelled.take(1);
    CHECK(failure && failure->empty());
    Channel mismatch;
    CHECK(mismatch.submit(Bytes{1}, 12, until) == 1 && mismatch.submit(Bytes{2}, 12, until) == 2);
    CHECK(mismatch.receive() && mismatch.receive(Bytes{9}));
    failure = mismatch.take(2);
    CHECK(failure && failure->empty() && mismatch.closed());
    failure = mismatch.take(1);
    CHECK(failure && failure->empty());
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
    auto basic = request(Sample::basic);
    CHECK(trust_decode_request(basic.data(), uint32_t(basic.size()), &decoded) == TRUST_APPLE_BASIC_X509_DECODED);
    CHECK(decoded.basic_x509 && !decoded.reference_name[0] && decoded.presented.count == 1);
    using iuwp::trust::bootstrap::requestOperation;
    CHECK(requestOperation(basic) == 8);
    constexpr uint64_t networkingAnalytics = 113; // Observed in iOS 27.3 24C69.
    auto analytics = dictionary([](Writer& root) {
        root.container("eventAttributes", wire::dictionary, [](Writer&) {});
        root.unsignedInteger("operation", networkingAnalytics);
        root.text("eventName", "fixture");
    });
    CHECK(requestOperation(analytics) == networkingAnalytics && rejected(analytics, TRUST_UNKNOWN_FIELD));
    CHECK(!requestOperation(dictionary([](Writer& root) { root.integer("operation", 8); })));
    CHECK(!requestOperation(dictionary([](Writer& root) {
        root.unsignedInteger("operation", 8);
        root.unsignedInteger("operation", networkingAnalytics);
    })));
    CHECK(rejected(request(Sample::basicOnline), TRUST_UNSUPPORTED_POLICY));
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
    bytes = iuwp::launchd::checkInReply();
    CHECK(bytes.size() == sizeof reply && !std::memcmp(bytes.data(), reply, sizeof reply));
    constexpr uint32_t empty[]{0x40585043, 5, 0xf000, 4, 0};
    bytes = iuwp::launchd::domainInfo();
    CHECK(bytes.size() == sizeof empty && !std::memcmp(bytes.data(), empty, sizeof empty));
    return checkReplies();
}
