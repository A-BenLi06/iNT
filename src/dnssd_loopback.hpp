// An explicit loopback DNS-SD provider. Each subscription uses a connected
// UDP socket with one fixed 127.0.0.1 peer. Windows supplies the DNS codec.
#pragma once
#include <windns.h>
#include <bit>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include "dns_lookup.hpp"

namespace iuwp {
class LoopbackBrowse {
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
    uint16_t nonce = 0;
    static inline std::atomic_uint live{0};
    struct Packet {
        DNS_HEADER head{};
        std::array<char, 1472 - sizeof(DNS_HEADER)> data{};
    };
    static_assert(sizeof(Packet) == 1472);

    static std::string dnsKey(std::string_view name) {
        if (name.ends_with('.')) name.remove_suffix(1);
        std::string key(name);
        for (auto& c : key) if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        return key;
    }
public:
    static constexpr size_t limit = 16;
    using Records = std::map<std::string, Clock::time_point>;
    Records records;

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
    static bool full() { return live.load() >= limit; }
    LoopbackBrowse(const LoopbackBrowse&) = delete;
    explicit LoopbackBrowse(std::string query, uint16_t port) : name(std::move(query)) {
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
    ~LoopbackBrowse() {
        if (good()) closesocket(fd);
        --live;
    }

    // A well-formed authoritative response is a fresh snapshot for this
    // service type. Absent a response, retain records only until their TTL.
    std::optional<Records> poll() {
        auto now = Clock::now();
        Packet packet;
        std::optional<Records> answer;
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
            Records next;
            const auto owner = dnsKey(name);
            const auto suffix = "." + owner;
            for (auto entry = result; entry; entry = entry->pNext) {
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
            lastResponse = now;
            answer = std::move(next);
        }
        if (now >= refresh) {
            refresh = now + std::chrono::milliseconds(500);
            if (!++nonce) ++nonce;
            DWORD bytes = sizeof packet;
            if (api().write(reinterpret_cast<PDNS_MESSAGE_BUFFER>(&packet), &bytes, name.data(),
                            DNS_TYPE_PTR, nonce, FALSE)) {
                question.assign(packet.data.begin(), packet.data.begin() + (bytes - sizeof packet.head));
                send(fd, reinterpret_cast<const char*>(&packet), int(bytes), 0);
            }
        }
        if (answer) return answer;
        if (std::none_of(records.begin(), records.end(), [&](const auto& item) { return item.second <= now; }))
            return {};
        auto unexpired = records;
        std::erase_if(unexpired, [&](const auto& item) { return item.second <= now; });
        return unexpired;
    }
};
}
