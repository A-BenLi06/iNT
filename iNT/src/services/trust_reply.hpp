// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/trust-reply/{sender.c,README.md}.
#pragma once
#include "../../third_party/ioswine/scene.hpp"
#include "../../third_party/ioswine/trust_request.hpp"
#include <cstdint>
#include <string_view>
#include <vector>

namespace iuwp::trust {
enum class Verdict { trusted, wrongHost, missingIssuer, unknownRoot, expired, invalid, unsupported };

// Encode a completed evaluation. Only the verifier may select trusted. The
// chain is its actual leaf-first path, including any root it used.
inline std::vector<uint8_t> reply(Verdict result, const std::vector<std::vector<uint8_t>>& chain) {
    using Writer = ioswine::scene::detail::Writer;
    namespace wire = ioswine::xpc::detail;
    using Bytes = std::vector<uint8_t>;
    auto data = [](Writer& writer, std::string_view key, const Bytes& bytes) {
        writer.entry(key, wire::data);
        writer.word(uint32_t(bytes.size()));
        writer.bytes.insert(writer.bytes.end(), bytes.begin(), bytes.end());
        while (writer.bytes.size() % 4) writer.bytes.push_back(0);
    };

    if (chain.empty() || chain.size() > ioswine::trust::TRUST_MAX_CERTS) result = Verdict::unsupported;
    for (const auto& cert : chain) {
        if (cert.empty() || cert.size() > ioswine::trust::TRUST_MAX_DER) result = Verdict::unsupported;
    }
    Bytes body;
    Writer writer{body};
    writer.word(wire::magic);
    writer.word(wire::version);
    writer.container({}, wire::dictionary, [&](Writer& root) {
        int64_t status = 5; // kSecTrustResultRecoverableTrustFailure
        std::string_view check;
        size_t failed = 0;
        switch (result) {
        case Verdict::trusted: status = 4; break; // kSecTrustResultUnspecified
        case Verdict::wrongHost: check = "SSLHostname"; break;
        case Verdict::missingIssuer: check = "MissingIntermediate"; failed = chain.size() - 1; break;
        case Verdict::unknownRoot: check = "AnchorTrusted"; failed = chain.size() - 1; break;
        case Verdict::expired: check = "TemporalValidity"; break;
        case Verdict::invalid: status = 6; break; // Fatal failure without a specific policy check.
        default:
            root.container("error", wire::dictionary, [](Writer& error) {
                error.text("domain", "NSOSStatusErrorDomain");
                error.integer("code", -4);
            });
            return;
        }
        root.integer("result", status);

        // One DER plist: a SEQUENCE with one SET per certificate. A failed
        // check adds a SEQUENCE of a UTF8String and BOOLEAN FALSE to its SET.
        // With at most 16 slots and one check, all lengths are short form.
        static_assert(2 * ioswine::trust::TRUST_MAX_CERTS + 7 + sizeof("MissingIntermediate") - 1 < 128);
        Bytes details{0x30, 0};
        for (size_t i = 0; i < chain.size(); ++i) {
            if (i != failed || check.empty()) {
                details.insert(details.end(), {0x31, 0});
                continue;
            }
            details.insert(details.end(), {0x31, uint8_t(check.size() + 7), 0x30,
                           uint8_t(check.size() + 5), 0x0c, uint8_t(check.size())});
            details.insert(details.end(), check.begin(), check.end());
            details.insert(details.end(), {1, 1, 0});
        }
        details[1] = uint8_t(details.size() - 2);
        data(root, "details", details);
        root.array("chain", [&](Writer& items) {
            for (const auto& cert : chain) data(items, {}, cert);
        });
    });
    return body;
}
} // namespace iuwp::trust
