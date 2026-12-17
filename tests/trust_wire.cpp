// Synthetic Security.framework op 8 requests, following ioswine NetProbe's
// trust_request_test.c. Opaque marker bytes exercise copying, never trust.
#include "../third_party/ioswine/scene.hpp"
#include "../third_party/ioswine/trust_request.hpp"
#include <algorithm>
#include <cstring>

using namespace ioswine::trust;
using ioswine::scene::detail::Writer;
namespace wire = ioswine::xpc::detail;
using Bytes = std::vector<uint8_t>;
enum class Sample {
    tls, anchored, legacy, otherPolicy, unknownOption, duplicate, missingField,
    badUsage, partialExtension, changedExtension, unknownKey, tooManyCerts
};

static Bytes request(Sample sample) {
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

int main() {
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
    auto bytes = request(Sample::tls);
    for (size_t n = 0; n < bytes.size(); ++n)
        CHECK(rejected({bytes.data(), n}, TRUST_BAD_WIRE));
    bytes.push_back(0);
    CHECK(rejected(bytes, TRUST_BAD_WIRE));
    bytes.resize(TRUST_MAX_WIRE + 1);
    CHECK(rejected(bytes, TRUST_LIMIT));
    return 0;
}
