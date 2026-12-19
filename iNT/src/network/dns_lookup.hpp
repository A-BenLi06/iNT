#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

// Zig's MinGW import library exports both functions, but its ws2tcpip.h
// only declares GetAddrInfoExW. Windows 10 supplies all three.
#ifdef __MINGW32__
extern "C" WINSOCK_API_LINKAGE int WSAAPI GetAddrInfoExCancel(LPHANDLE);
extern "C" WINSOCK_API_LINKAGE int WSAAPI GetAddrInfoExOverlappedResult(LPOVERLAPPED);
#endif

namespace iuwp {
inline int startWinsock() {
    struct Startup {
        WSADATA data{};
        int error = WSAStartup(MAKEWORD(2, 2), &data);
        ~Startup() { if (!error) WSACleanup(); }
    };
    static Startup startup;
    return startup.error;
}

// Stable storage for a single asynchronous Windows name-service request.
// Only the scheduler examines results. The OS never sees a guest pointer.
class DnsLookup {
    using Clock = std::chrono::steady_clock;
    static inline std::atomic_uint live = 0;
    OVERLAPPED operation{};
    HANDLE cancel = nullptr;
    ADDRINFOEXW hints{};
    PADDRINFOEXW records = nullptr;
    std::wstring host;
    Clock::time_point deadline;
    int error = 0;

    void stop() {
        if (error != WSA_IO_PENDING) return;
        if (cancel) GetAddrInfoExCancel(&cancel);
        // The event covers both normal completion racing us and cancellation.
        // The OVERLAPPED and ppResult must remain valid until it is signalled.
        WaitForSingleObject(operation.hEvent, INFINITE);
        error = GetAddrInfoExOverlappedResult(&operation);
    }
public:
    struct Address {
        unsigned type;
        std::array<uint8_t, 16> bytes{};
        bool operator==(const Address&) const = default;
    };
    static bool full() { return live.load() >= 32; }
    DnsLookup(const DnsLookup&) = delete;
    DnsLookup& operator=(const DnsLookup&) = delete;
    DnsLookup(std::string_view name, unsigned protocols)
        : host(name.begin(), name.end()), deadline(Clock::now() + std::chrono::seconds(5)) {
        ++live;
        error = startWinsock();
        if (error) return;
        operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!operation.hEvent) { error = WSA_NOT_ENOUGH_MEMORY; return; }
        hints.ai_family = protocols == 1 ? AF_INET : protocols == 2 ? AF_INET6 : AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        error = GetAddrInfoExW(host.c_str(), nullptr, NS_DNS, nullptr, &hints, &records,
                               nullptr, &operation, nullptr, &cancel);
    }
    ~DnsLookup() {
        stop();
        if (records) FreeAddrInfoExW(records);
        if (operation.hEvent) CloseHandle(operation.hEvent);
        --live;
    }
    bool completed() {
        if (error != WSA_IO_PENDING) return true;
        if (WaitForSingleObject(operation.hEvent, 0) == WAIT_OBJECT_0)
            error = GetAddrInfoExOverlappedResult(&operation);
        else if (Clock::now() >= deadline) {
            stop();
            error = WSAETIMEDOUT;
        } else return false;
        return true;
    }
    int32_t result(std::vector<Address>& out) const {
        if (error == WSAETIMEDOUT) return -65568; // kDNSServiceErr_Timeout
        if (error == WSAHOST_NOT_FOUND || error == WSANO_DATA) return -65554;
        if (error) return -65562; // transient resolver failure
        for (auto* it = records; it && out.size() < 32; it = it->ai_next) {
            if (!it->ai_addr) continue;
            Address a{};
            if (it->ai_family == AF_INET && it->ai_addrlen >= sizeof(sockaddr_in)) {
                a.type = 1;
                std::memcpy(a.bytes.data(), &reinterpret_cast<sockaddr_in*>(it->ai_addr)->sin_addr, 4);
            } else if (it->ai_family == AF_INET6 && it->ai_addrlen >= sizeof(sockaddr_in6)) {
                auto* v6 = reinterpret_cast<sockaddr_in6*>(it->ai_addr);
                if (v6->sin6_scope_id) continue; // no mapping for Windows scope IDs
                a.type = 28;
                std::memcpy(a.bytes.data(), &v6->sin6_addr, 16);
            } else continue;
            if (std::find(out.begin(), out.end(), a) == out.end()) out.push_back(a);
        }
        return out.empty() ? -65554 : 0;
    }
};
} // namespace iuwp
