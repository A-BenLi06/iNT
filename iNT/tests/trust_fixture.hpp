#pragma once
// Synthetic Security.framework op 8 requests, following ioswine NetProbe's
// trust_request_test.c. Opaque marker bytes exercise copying, never trust.
#include "../third_party/ioswine/scene.hpp"
#include "../third_party/ioswine/trust_request.hpp"
#include <bit>

namespace trust_fixture {
using namespace ioswine::trust;
using ioswine::scene::detail::Writer;
namespace wire = ioswine::xpc::detail;
using Bytes = std::vector<uint8_t>;
enum class Sample {
    tls, anchored, legacy, otherPolicy, unknownOption, duplicate, missingField,
    badUsage, partialExtension, changedExtension, unknownKey, tooManyCerts, basic, basicOnline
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
                if (sample == Sample::basic || sample == Sample::basicOnline) {
                    pair.text({}, "1.2.840.113635.100.1.2++basicX509");
                    pair.container({}, wire::dictionary, [&](Writer& p) {
                        for (auto name : {"BasicConstraints", "CriticalExtensions", "TemporalValidity",
                                          "WeakKeySize", "WeakSignature", "UnparseableExtension",
                                          "DuplicateExtension", "IdLinkage", "NonEmptySubject",
                                          "BlackListedLeaf", "GrayListedLeaf"}) p.boolean(name, true);
                        p.boolean("NoNetworkAccess", sample == Sample::basic);
                    });
                    return;
                }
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

static Bytes dictionary(auto fill) {
    Bytes body;
    Writer w{body};
    w.word(wire::magic);
    w.word(wire::version);
    w.container({}, wire::dictionary, fill);
    return body;
}
} // namespace trust_fixture
