// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <windows.h>
#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace iuwp {
// Optional WSM IPC client. Only the private session launcher supplies both
// environment settings. Do not search PATH or an application bundle for code.
class SessionIpc {
    std::shared_ptr<void> module;
    void* task = nullptr;
    void (*close)(void*) = nullptr;
    uint32_t (*control)(void*, uint32_t, uint32_t, uint32_t) = nullptr;
    uint32_t (*message)(void*, uint32_t, void*, uint32_t, uint32_t, void*, uint32_t*) = nullptr;
    void* (*section)(void*, uint64_t*, uint32_t, const void**) = nullptr;
    void (*releaseSection)(void*, uint64_t, uint32_t, const void*) = nullptr;
public:
    std::string service;
    SessionIpc() {
#if defined(_WIN64) && (defined(__x86_64__) || defined(_M_X64))
        char key[128];
        auto n = GetEnvironmentVariableA("IUWP_IPC_SERVICE", key, sizeof key);
        if (!n || n >= sizeof key || !GetEnvironmentVariableW(L"WSM_SESSION", nullptr, 0)) return;
        std::string_view requested(key, n);
        if (requested.starts_with("com.apple.") || requested == "com.apple" ||
            requested.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_")
                != std::string_view::npos) return;
        service = requested;
#endif
    }
    SessionIpc(const SessionIpc&) = delete;
    ~SessionIpc() {
        if (task) close(task);
    }
    bool connect() {
        if (task || module || service.empty()) return task && !lost();
        auto dll = LoadLibraryExW(L"iuwp_phase3.dll", nullptr,
                             LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return false;
        module = std::shared_ptr<void>(dll, FreeLibrary);
        auto open = std::bit_cast<void*(*)()>(GetProcAddress(dll, "phase3_open"));
        close = std::bit_cast<decltype(close)>(GetProcAddress(dll, "phase3_close"));
        control = std::bit_cast<decltype(control)>(GetProcAddress(dll, "phase3_v2_control"));
        message = std::bit_cast<decltype(message)>(GetProcAddress(dll, "phase3_v3_message"));
        section = std::bit_cast<decltype(section)>(GetProcAddress(dll, "phase3_section"));
        releaseSection = std::bit_cast<decltype(releaseSection)>(GetProcAddress(dll, "phase3_release_section"));
        if (open && close && control && message && section && releaseSection) task = open();
        return task != nullptr;
    }
    enum Action : uint32_t { allocate = 1, publish, lookup, destroy, insert, release, type, limit, pid, senders, sender, checkIn, disconnected, generation };
    bool lost() { return task && call(disconnected) == 1; }
    uint32_t call(Action op, uint32_t port = 0, uint32_t arg = 0) {
        return control(task, op, port, arg);
    }
    uint32_t send(std::vector<uint8_t>& bytes, std::vector<uint8_t>& aux, uint32_t timeout) {
        auto size = uint32_t(aux.size());
        return message(task, 0, bytes.data(), uint32_t(bytes.size()), timeout, aux.data(), &size);
    }
    uint32_t poll(uint32_t port, std::vector<uint8_t>& bytes, std::vector<uint8_t>& aux) {
        uint32_t size = 1024;
        aux.resize(size);
        auto kr = message(task, port, bytes.data(), uint32_t(bytes.size()), 0, aux.data(), &size);
        if (!kr) aux.resize(size);
        return kr;
    }
    // addr is zero for an outgoing snapshot, or a WSM VM address on receive.
    // An incoming view can outlive both the queued message and this client.
    std::shared_ptr<void> mapping(uint64_t& addr, uint32_t length) {
        const void* lease = nullptr;
        void* view = section(task, &addr, length, &lease);
        if (!view) return {};
        return {view, [release = releaseSection, owner = module, client = lease ? nullptr : task,
                       addr, length, lease](void*) {
            release(client, addr, length, lease);
        }};
    }
};
} // namespace iuwp
