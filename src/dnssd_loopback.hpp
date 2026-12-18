// An explicit loopback DNS-SD provider. Each subscription uses a connected
// UDP socket with one fixed 127.0.0.1 peer. Windows supplies the DNS codec.
#pragma once
#include <windns.h>
#include <bit>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include "dns_lookup.hpp"

namespace iuwp {
class LoopbackQuery {
    using Clock = std::chrono::steady_clock;
    struct WinsockDns {
        decltype(&DnsWriteQuestionToBuffer_UTF8) write = nullptr;
        decltype(&DnsExtractRecordsFromMessage_UTF8) read = nullptr;
        decltype(&DnsFree) release = nullptr;
        WinsockDns() {
            if (auto dll = LoadLibraryExW(L"dnsapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
                write = std::bit_cast<decltype(write)>(GetProcAddress(dll, "DnsWriteQuestionToBuffer_UTF8"));
                read = std::bit_cast<decltype(read)>(GetProcAddress(dll, "DnsExtractRecordsFromMessage_UTF8"));
                release = std::bit_cast<decltype(release)>(GetProcAddress(dll, "DnsFree"));
            }
        }
    };
    static const WinsockDns& api() { static const WinsockDns dll; return dll; }

    SOCKET fd = INVALID_SOCKET;
    Clock::time_point refresh{}, lastResponse = Clock::now();
    std::vector<uint8_t> question;
    static constexpr auto responseTimeout = std::chrono::seconds(5);
    std::string name;
    const WORD type;
    uint16_t nonce = 0;
    static inline std::atomic_uint live{0};
    struct Packet {
        DNS_HEADER head{};
        std::array<char, 1472 - sizeof(DNS_HEADER)> data{};
    };
    static_assert(sizeof(Packet) == 1472);

public:
    static std::string dnsKey(std::string_view name) {
        if (name.ends_with('.')) name.remove_suffix(1);
        std::string key(name);
        for (auto& c : key) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        return key;
    }
    static constexpr size_t limit = 16;
    using Records = std::map<std::string, Clock::time_point>;
    struct Txt {
        std::vector<uint8_t> bytes;
        DWORD ttl;
        Clock::time_point expiry;
    };
    struct Service {
        std::string host;
        uint16_t port;
        Clock::time_point expiry;
    };

    static uint16_t configuredPort() {
        // Read host launch environment only. --guest-env cannot supply this.
        wchar_t value[6]{};
        auto length = GetEnvironmentVariableW(L"INT_DNSSD_LOOPBACK_PORT", value, 6);
        if (!length || length >= 6) return 0;
        unsigned port = 0;
        for (auto digit : std::wstring_view(value, length)) {
            if (digit < L'0' || digit > L'9') return 0;
            port = port * 10 + unsigned(digit - L'0');
        }
        return port <= 65535 ? uint16_t(port) : 0;
    }

    bool unreachable() const { return Clock::now() - lastResponse >= responseTimeout; }
    bool good() const { return fd != INVALID_SOCKET; }
    static bool full(size_t needed = 1) { return live.load() + needed > limit; }
    LoopbackQuery(const LoopbackQuery&) = delete;
    LoopbackQuery(std::string query, uint16_t port, WORD recordType)
        : name(std::move(query)), type(recordType) {
        ++live;
        if (!api().write || !api().read || !api().release || startWinsock()) return;
        fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (!good()) return;
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        peer.sin_port = htons(port);
        u_long nonblocking = 1;
        if (connect(fd, reinterpret_cast<const sockaddr*>(&peer), sizeof peer) ||
            ioctlsocket(fd, FIONBIO, &nonblocking)) {
            closesocket(fd);
            fd = INVALID_SOCKET;
        }
    }
    ~LoopbackQuery() {
        if (good()) closesocket(fd);
        --live;
    }

private:
    template<class Consume>
    void poll(Consume consume) {
        auto now = Clock::now();
        Packet packet;
        const auto owner = dnsKey(name);
        for (int budget = 0; budget < 8; ++budget) {
            int size = recv(fd, reinterpret_cast<char*>(&packet), sizeof packet, 0);
            if (size == SOCKET_ERROR) break;
            auto& h = packet.head;
            if (size < int(sizeof h) || question.empty() || !nonce || ntohs(h.Xid) != nonce || !h.IsResponse ||
                h.Opcode || h.Truncation || !h.Authoritative || (h.ResponseCode != 0 && h.ResponseCode != 3) ||
                ntohs(h.QuestionCount) != 1 || ntohs(h.AnswerCount) > limit ||
                question.size() > size_t(size) - sizeof h ||
                std::memcmp(question.data(), packet.data.data(), question.size())) continue;
            DNS_BYTE_FLIP_HEADER_COUNTS(&h);
            PDNS_RECORDA result = nullptr;
            auto code = api().read(reinterpret_cast<PDNS_MESSAGE_BUFFER>(&packet), WORD(size), &result);
            std::unique_ptr<DNS_RECORDA, void(*)(PDNS_RECORDA)> owned(result, [](PDNS_RECORDA p) {
                api().release(p, DnsFreeRecordList);
            });
            if (code && !((code == DNS_INFO_NO_RECORDS || code == DNS_ERROR_RCODE_NAME_ERROR) &&
                          !h.AnswerCount)) continue;
            // The raw answer region starts immediately after the already
            // validated question. Only Windows-decoded owners are trusted.
            const auto raw = std::span(reinterpret_cast<const uint8_t*>(packet.data.data()),
                                       size_t(size) - sizeof h).subspan(question.size());
            if (consume(result, owner, now, raw, h.AnswerCount)) lastResponse = now;
        }
        if (now >= refresh) {
            refresh = now + std::chrono::milliseconds(500);
            if (!++nonce) ++nonce;
            DWORD bytes = sizeof packet;
            if (api().write(reinterpret_cast<PDNS_MESSAGE_BUFFER>(&packet), &bytes, name.data(),
                            type, nonce, FALSE)) {
                question.assign(packet.data.begin(), packet.data.begin() + (bytes - sizeof packet.head));
                send(fd, reinterpret_cast<const char*>(&packet), int(bytes), 0);
            }
        }
    }

    static unsigned read16(std::span<const uint8_t> bytes, size_t at) {
        return (unsigned(bytes[at]) << 8) | bytes[at + 1];
    }

    // Windows' TXT representation contains C strings and loses embedded NUL
    // lengths. Preserve the original RDATA after verifying the owner with
    // the Windows decoded answer. Only one matching TXT RDATA may be used.
    static std::optional<std::vector<uint8_t>> txtBytes(std::span<const uint8_t> wire, int count) {
        std::optional<std::vector<uint8_t>> result;
        for (int i = 0; i < count; ++i) {
            size_t end = 0;
            while (end < wire.size() && wire[end] > 0 && wire[end] <= 63)
                end += 1 + wire[end];
            if (end >= wire.size()) return {};
            if (!wire[end]) ++end;
            else if ((wire[end] & 0xc0) == 0xc0) end += 2;
            else return {};
            if (wire.size() < end + 10) return {};
            unsigned length = read16(wire, end + 8);
            if (wire.size() < end + 10 + length) return {};
            if (read16(wire, end) == DNS_TYPE_TEXT && read16(wire, end + 2) == 1) {
                if (result || !length || length > 1300) return {};
                auto value = wire.subspan(end + 10, length);
                size_t at = 0;
                while (at < value.size()) at += 1 + value[at];
                if (at != value.size()) return {};
                result.emplace(value.begin(), value.end());
            }
            wire = wire.subspan(end + 10 + length);
        }
        return result;
    }

public:
    // A valid authoritative result replaces the previously observed set.
    // Absence of a reply only permits records to expire at their TTL.
    std::optional<Records> ptr(const Records& records) {
        std::optional<Records> answer;
        poll([&](auto entries, const auto& owner, auto now, auto, auto) {
            Records next;
            const auto suffix = "." + owner;
            for (auto entry = entries; entry; entry = entry->pNext) {
                if (entry->wType != DNS_TYPE_PTR || entry->Flags.S.Section != DnsSectionAnswer ||
                    !entry->pName || dnsKey(entry->pName) != owner || !entry->Data.PTR.pNameHost ||
                    !entry->dwTtl) continue;
                std::string_view raw(entry->Data.PTR.pNameHost);
                if (!dnsKey(raw).ends_with(suffix)) continue;
                if (raw.ends_with('.')) raw.remove_suffix(1);
                auto label = raw.substr(0, raw.size() - suffix.size());
                if (label.empty() || label.size() > 63 ||
                    std::any_of(label.begin(), label.end(), [](unsigned char c) { return c < 32 || c == 127; }))
                    continue;
                next.emplace(label, now + std::chrono::seconds(std::min(entry->dwTtl, DWORD(60))));
            }
            answer = std::move(next);
            return true;
        });
        if (answer) return answer;
        const auto now = Clock::now();
        if (std::none_of(records.begin(), records.end(), [&](const auto& item) { return item.second <= now; }))
            return {};
        auto unexpired = records;
        std::erase_if(unexpired, [&](const auto& item) { return item.second <= now; });
        return unexpired;
    }

    // Outer optional distinguishes no new reply from an authoritative
    // negative response, which clears any previous TXT record.
    std::optional<std::optional<Txt>> txt() {
        std::optional<std::optional<Txt>> answer;
        poll([&](auto entries, const auto& owner, auto now, auto wire, int count) {
            PDNS_RECORDA record = nullptr;
            for (auto entry = entries; entry; entry = entry->pNext) {
                if (entry->wType != DNS_TYPE_TEXT || entry->Flags.S.Section != DnsSectionAnswer)
                    continue;
                if (record || !entry->pName || dnsKey(entry->pName) != owner) return false;
                record = entry;
            }
            if (!record || !record->dwTtl) {
                answer.emplace();
                return true;
            }
            auto bytes = txtBytes(wire, count);
            if (!bytes) return false;
            auto ttl = std::min(record->dwTtl, DWORD(60));
            answer.emplace(Txt{std::move(*bytes), ttl, now + std::chrono::seconds(ttl)});
            return true;
        });
        return answer;
    }

    std::optional<std::optional<Service>> srv() {
        std::optional<std::optional<Service>> answer;
        poll([&](auto entries, const auto& owner, auto now, auto, auto) {
            PDNS_RECORDA record = nullptr;
            for (auto entry = entries; entry; entry = entry->pNext) {
                if (entry->wType != DNS_TYPE_SRV || entry->Flags.S.Section != DnsSectionAnswer)
                    continue;
                if (record || !entry->pName || dnsKey(entry->pName) != owner) return false;
                record = entry;
            }
            if (!record || !record->dwTtl || !record->Data.SRV.wPort ||
                !record->Data.SRV.pNameTarget || dnsKey(record->Data.SRV.pNameTarget).empty()) {
                answer.emplace();
                return true;
            }
            auto ttl = std::min(record->dwTtl, DWORD(60));
            answer.emplace(Service{record->Data.SRV.pNameTarget, record->Data.SRV.wPort,
                                   now + std::chrono::seconds(ttl)});
            return true;
        });
        return answer;
    }
};
}
