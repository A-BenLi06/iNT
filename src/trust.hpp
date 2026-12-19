#pragma once
#include "trust_reply.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <algorithm>
#include <cstdio>
#include <memory>
#include <span>
#include <string>

namespace iuwp::trust {
using Request = ioswine::trust::trust_request;
using Chain = std::vector<std::vector<uint8_t>>;

// Only the observed server policies. Public trust requires Apple's trust
// assets and CT policy. Never substitute the Windows user's personal roots.
inline bool supported(const Request& q) {
    using namespace ioswine::trust;
    constexpr unsigned optional = TRUST_OPTION(TR_KEY_USAGE) | TRUST_OPTION(TR_NO_NETWORK);
    constexpr unsigned all = TRUST_OPTION(TR_OPTION_COUNT) - 1;
    constexpr unsigned checks = TRUST_OPTION(TR_NO_NETWORK) - 2;
    if ((q.options | optional) != all || (q.true_options & checks) != checks ||
        (q.has_anchors && !q.anchors_only) || q.eku_count != 3 || q.hash_count != 4) return false;
    constexpr uint8_t any[]{0x55,0x1d,0x25,0x00}, server[]{0x2b,6,1,5,5,7,3,1};
    if (q.eku[0].size || q.eku[1].size != sizeof any || q.eku[2].size != sizeof server ||
        std::memcmp(q.eku[1].data, any, sizeof any) || std::memcmp(q.eku[2].data, server, sizeof server))
        return false;
    constexpr std::string_view weak[]{"SignatureDigestMD2", "SignatureDigestMD4",
                                      "SignatureDigestMD5", "SignatureDigestSHA1"};
    for (size_t i = 0; i < std::size(weak); ++i) if (q.hash[i] != weak[i]) return false;
    return true;
}

inline PCERT_EXTENSION extension(PCERT_INFO info, const char* oid) {
    return CertFindExtension(oid, info->cExtension, info->rgExtension);
}

// Require exact ASCII DNS or binary IP subjectAltName in addition to the
// Windows SSL policy. No common-name fallback or wildcard expansion.
inline bool matches(PCERT_INFO info, const std::wstring& name) {
    auto ext = extension(info, szOID_SUBJECT_ALT_NAME2);
    if (!ext) return false;
    CERT_ALT_NAME_INFO* names = nullptr;
    DWORD size = 0;
    if (!CryptDecodeObjectEx(X509_ASN_ENCODING, X509_ALTERNATE_NAME, ext->Value.pbData,
                             ext->Value.cbData, CRYPT_DECODE_ALLOC_FLAG, nullptr, &names, &size)) return false;
    std::unique_ptr<CERT_ALT_NAME_INFO, decltype(&LocalFree)> release(names, LocalFree);
    uint8_t ip[16];
    unsigned length = InetPtonW(AF_INET, name.c_str(), ip) == 1 ? 4 :
                      InetPtonW(AF_INET6, name.c_str(), ip) == 1 ? 16 : 0;
    if (!length && (name.find_first_not_of(L"0123456789.") == name.npos ||
                    name.find_first_not_of(L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-") != name.npos))
        return false;
    for (DWORD i = 0; i < names->cAltEntry; ++i) {
        const auto& entry = names->rgAltEntry[i];
        if (length && entry.dwAltNameChoice == CERT_ALT_NAME_IP_ADDRESS &&
            entry.IPAddress.cbData == length && !std::memcmp(ip, entry.IPAddress.pbData, length)) return true;
        if (!length && entry.dwAltNameChoice == CERT_ALT_NAME_DNS_NAME &&
            CompareStringOrdinal(name.c_str(), -1, entry.pwszDNSName, -1, TRUE) == CSTR_EQUAL) return true;
    }
    return false;
}

inline bool certificatePolicy(PCERT_INFO info, const Request& q, DWORD depth) {
    for (DWORD i = 0; i < info->cExtension; ++i)
        if (extension(info, info->rgExtension[i].pszObjId) != &info->rgExtension[i]) return false;
    // Check the anchor as well. A trust store may contain non-CA entries.
    auto constraints = extension(info, szOID_BASIC_CONSTRAINTS2);
    CERT_BASIC_CONSTRAINTS2_INFO basic{};
    DWORD length = sizeof basic;
    if (!constraints || !CryptDecodeObjectEx(X509_ASN_ENCODING, X509_BASIC_CONSTRAINTS2,
            constraints->Value.pbData, constraints->Value.cbData, 0, nullptr, &basic, &length) ||
        bool(basic.fCA) != bool(depth) || (basic.fPathLenConstraint && depth > 0 && depth - 1 > basic.dwPathLenConstraint))
        return false;
    if (depth && extension(info, szOID_KEY_USAGE)) {
        BYTE usage[2]{};
        if (!CertGetIntendedKeyUsage(X509_ASN_ENCODING, info, usage, sizeof usage) ||
            !(usage[0] & CERT_KEY_CERT_SIGN_KEY_USAGE)) return false;
    }
    std::string_view sig = info->SignatureAlgorithm.pszObjId;
    if (sig != szOID_RSA_SHA256RSA && sig != szOID_RSA_SHA384RSA && sig != szOID_RSA_SHA512RSA &&
        sig != szOID_ECDSA_SHA256 && sig != szOID_ECDSA_SHA384 && sig != szOID_ECDSA_SHA512) return false;
    auto& key = info->SubjectPublicKeyInfo;
    std::string_view oid = key.Algorithm.pszObjId;
    auto minimum = oid == szOID_RSA_RSA ? std::max<int64_t>(2048, q.rsa_min_bits) :
                   oid == szOID_ECC_PUBLIC_KEY ? std::max<int64_t>(256, q.ec_min_bits) : 0;
    if (!minimum) return false;
    BCRYPT_KEY_HANDLE h = nullptr;
    if (!CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, &key, 0, nullptr, &h)) return false;
    DWORD bits = 0, size = 0;
    auto status = BCryptGetProperty(h, BCRYPT_KEY_LENGTH, reinterpret_cast<PUCHAR>(&bits), sizeof bits, &size, 0);
    BCryptDestroyKey(h);
    return status == 0 && size == sizeof bits && bits >= minimum;
}

inline uint64_t ticks(FILETIME time) {
    return uint64_t(time.dwHighDateTime) << 32 | time.dwLowDateTime;
}

inline bool leafPolicy(PCCERT_CONTEXT leaf, const Request& q) {
    auto info = leaf->pCertInfo;
    if (info->Subject.cbData <= 2 || !extension(info, szOID_ENHANCED_KEY_USAGE)) return false;
    DWORD size = 0;
    if (!CertGetEnhancedKeyUsage(leaf, CERT_FIND_EXT_ONLY_ENHKEY_USAGE_FLAG, nullptr, &size)) return false;
    std::vector<uint8_t> buffer(size);
    auto usage = reinterpret_cast<PCERT_ENHKEY_USAGE>(buffer.data());
    if (!CertGetEnhancedKeyUsage(leaf, CERT_FIND_EXT_ONLY_ENHKEY_USAGE_FLAG, usage, &size)) return false;
    bool server = false;
    for (DWORD i = 0; i < usage->cUsageIdentifier; ++i)
        server |= std::string_view(usage->rgpszUsageIdentifier[i]) == szOID_PKIX_KP_SERVER_AUTH;
    if (!server) return false;
    if (extension(info, szOID_KEY_USAGE)) {
        BYTE ku[2]{};
        if (!CertGetIntendedKeyUsage(X509_ASN_ENCODING, info, ku, sizeof ku)) return false;
        auto required = q.key_usage[0] == 4 ? CERT_KEY_ENCIPHERMENT_KEY_USAGE : CERT_DIGITAL_SIGNATURE_KEY_USAGE;
        if (!(ku[0] & required) || (ku[0] & CERT_KEY_CERT_SIGN_KEY_USAGE)) return false;
    }
    auto start = ticks(info->NotBefore), end = ticks(info->NotAfter);
    if (end <= start) return false;
    // Private anchor schedule dates are Unix nanoseconds, not CF seconds.
    for (unsigned i = 0; i < q.other_periods.count; ++i) {
        auto period = q.other_periods.entry[i];
        if (start >= uint64_t(116444736000000000LL + period.start_unix_ns / 100) &&
            double(end - start) > period.max_seconds * 1e7) return false;
    }
    return true;
}

struct Verification {
    HCERTSTORE roots = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    HCERTSTORE peers = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, CERT_STORE_CREATE_NEW_FLAG, nullptr);
    PCCERT_CONTEXT leaf = nullptr;
    HCERTCHAINENGINE engine = nullptr;
    PCCERT_CHAIN_CONTEXT path = nullptr;
    Verification() = default;
    Verification(const Verification&) = delete;
    Verification& operator=(const Verification&) = delete;
    ~Verification() {
        if (path) CertFreeCertificateChain(path);
        if (engine) CertFreeCertificateChainEngine(engine);
        if (leaf) CertFreeCertificateContext(leaf);
        if (peers) CertCloseStore(peers, 0);
        if (roots) CertCloseStore(roots, 0);
    }

    Verdict verify(const Request& q, Chain& chain, bool trace) {
        if (!roots || !peers || !supported(q)) return Verdict::unsupported;
        auto load = [&](HCERTSTORE store, const ioswine::trust::trust_chain& list) {
            for (unsigned i = 0; i < list.count; ++i) {
                auto [offset, size] = list.cert[i];
                auto der = q.der + offset;
                // Check the whole DER SEQUENCE. CryptoAPI also accepts a
                // certificate followed by data, which isn't a single cert.
                if (size < 4 || der[0] != 0x30 ||
                    !(der[1] == 0x82 ? (der[2] && size == 4u + der[2]*256 + der[3]) :
                      der[1] == 0x81 && der[2] >= 128 && size == 3u + der[2])) return false;
                if (!CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, der, size, CERT_STORE_ADD_ALWAYS,
                                                     store == peers && !i ? &leaf : nullptr)) return false;
            }
            return true;
        };
        if (!load(peers, q.presented) || !load(roots, q.anchors)) return Verdict::unsupported;
        CERT_CHAIN_ENGINE_CONFIG config{};
        config.cbSize = sizeof config;
        config.hExclusiveRoot = roots;
        config.dwFlags = CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL;
        if (!CertCreateCertificateChainEngine(&config, &engine)) return Verdict::unsupported;
        CERT_CHAIN_PARA parameters{};
        parameters.cbSize = sizeof parameters;
        char oid[] = szOID_PKIX_KP_SERVER_AUTH;
        char* server = oid;
        parameters.RequestedUsage = {USAGE_MATCH_TYPE_AND, {1, &server}};
        // SecTrust's supplied CFAbsoluteTime is seconds since 2001-01-01.
        auto time = uint64_t((q.verify_date_cf + 12622780800.0) * 1e7);
        FILETIME when{DWORD(time), DWORD(time >> 32)};
        constexpr DWORD offline = CERT_CHAIN_CACHE_ONLY_URL_RETRIEVAL | CERT_CHAIN_DISABLE_AIA |
                                  CERT_CHAIN_DISABLE_AUTH_ROOT_AUTO_UPDATE;
        if (!CertGetCertificateChain(engine, leaf, &when, peers, &parameters, offline, nullptr, &path) ||
            path->cChain != 1) return Verdict::unsupported;
        auto simple = path->rgpChain[0];
        if (!simple->cElement || simple->cElement > ioswine::trust::TRUST_MAX_CERTS) return Verdict::unsupported;
        // Windows 10 rejects hRestrictedOther combined with hExclusiveRoot.
        // Check every path element before returning any DER to the guest.
        auto inList = [&](PCCERT_CONTEXT cert, const ioswine::trust::trust_chain& list) {
            for (unsigned i = 0; i < list.count; ++i) {
                auto [offset, size] = list.cert[i];
                if (size == cert->cbCertEncoded && !std::memcmp(cert->pbCertEncoded, q.der + offset, size)) return true;
            }
            return false;
        };
        for (DWORD i = 0; i < simple->cElement; ++i) {
            auto cert = simple->rgpElement[i]->pCertContext;
            if (!inList(cert, q.presented) && !inList(cert, q.anchors)) return Verdict::unsupported;
            chain.emplace_back(cert->pbCertEncoded, cert->pbCertEncoded + cert->cbCertEncoded);
        }
        std::string_view host = q.reference_name;
        std::wstring name(host.begin(), host.end());
        SSL_EXTRA_CERT_CHAIN_POLICY_PARA ssl{};
        ssl.cbSize = sizeof ssl;
        ssl.dwAuthType = AUTHTYPE_SERVER;
        ssl.pwszServerName = name.data();
        CERT_CHAIN_POLICY_PARA policy{};
        policy.cbSize = sizeof policy;
        policy.pvExtraPolicyPara = &ssl;
        CERT_CHAIN_POLICY_STATUS status{};
        status.cbSize = sizeof status;
        if (!CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, path, &policy, &status))
            return Verdict::unsupported;
        auto error = path->TrustStatus.dwErrorStatus;
        if (trace) std::fprintf(stderr, " chain=%lx policy=%lx", error, status.dwError);
        if (CertVerifyTimeValidity(&when, leaf->pCertInfo)) return Verdict::expired;
        if (error & CERT_TRUST_IS_PARTIAL_CHAIN) return Verdict::missingIssuer;
        if (error & CERT_TRUST_IS_UNTRUSTED_ROOT) return Verdict::unknownRoot;
        if (error) return Verdict::invalid;
        if (!q.anchors_only || simple->cElement < 2 ||
            !inList(simple->rgpElement[simple->cElement-1]->pCertContext, q.anchors)) return Verdict::unknownRoot;
        if (status.dwError == DWORD(CERT_E_CN_NO_MATCH) || !matches(leaf->pCertInfo, name))
            return Verdict::wrongHost;
        if (status.dwError || !leafPolicy(leaf, q)) return Verdict::invalid;
        for (DWORD i = 0; i < simple->cElement; ++i) {
            auto info = simple->rgpElement[i]->pCertContext->pCertInfo;
            if (CertVerifyTimeValidity(&when, info) || !certificatePolicy(info, q, i)) return Verdict::invalid;
        }
        return Verdict::trusted;
    }
};

// Catalog sharing is restricted to offline SSL evaluations using the
// firmware trust store. Preserve the request bytes and let trustd verify them.
inline bool sharedEvaluation(const Request& request, ioswine::trust::trust_decode decoded) {
    using namespace ioswine::trust;
    return decoded == TRUST_APPLE_SSL_DECODED && !request.keychains_allowed && !request.has_anchors &&
           !request.anchors_only && (request.true_options & TRUST_OPTION(TR_NO_NETWORK));
}

inline std::vector<uint8_t> evaluate(std::span<const uint8_t> body, bool trace) {
    auto q = std::make_unique<Request>();
    auto decoded = ioswine::trust::trust_decode_request(body.data(), uint32_t(body.size()), q.get());
    Chain chain;
    auto verdict = decoded == ioswine::trust::TRUST_APPLE_SSL_DECODED ?
                   Verification{}.verify(*q, chain, trace) : Verdict::unsupported;
    if (trace) {
        constexpr const char* labels[]{"trusted", "wrong-host", "missing-issuer", "unknown-root",
                                       "expired", "invalid", "unsupported"};
        std::fprintf(stderr, " trust=%s decode=%d certs=%u anchors=%u", labels[unsigned(verdict)],
                     int(decoded), q->presented.count, q->anchors.count);
    }
    return reply(verdict, chain);
}
} // namespace iuwp::trust
