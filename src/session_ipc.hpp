// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <windows.h>
#include <bit>
#include <cstdint>
#include <string>
#include <vector>

namespace iuwp {
// Optional WSM IPC client. Only the private session launcher supplies both
// environment settings. Do not search PATH or an application bundle for code.
class SessionIpc {
    HMODULE dll = nullptr;
    void* task = nullptr;
    void (*close)(void*) = nullptr;
    uint32_t (*control)(void*, uint32_t, uint32_t, uint32_t) = nullptr;
    uint32_t (*message)(void*, uint32_t, void*, uint32_t, uint32_t) = nullptr;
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
        if (dll) FreeLibrary(dll);
    }
    bool connect() {
        if (task || dll || service.empty()) return task != nullptr;
        dll = LoadLibraryExW(L"iuwp_phase3.dll", nullptr,
                             LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return false;
        auto open = std::bit_cast<void*(*)()>(GetProcAddress(dll, "phase3_open"));
        close = std::bit_cast<decltype(close)>(GetProcAddress(dll, "phase3_close"));
        control = std::bit_cast<decltype(control)>(GetProcAddress(dll, "phase3_v2_control"));
        message = std::bit_cast<decltype(message)>(GetProcAddress(dll, "phase3_v2_message"));
        if (open && close && control && message) task = open();
        return task != nullptr;
    }
    enum Action : uint32_t { allocate = 1, publish, lookup, destroy, insert, release, type, limit, pid, senders, sender };
    uint32_t call(Action op, uint32_t port = 0, uint32_t arg = 0) {
        return control(task, op, port, arg);
    }
    uint32_t send(std::vector<uint8_t>& bytes, uint32_t timeout) {
        return message(task, 0, bytes.data(), uint32_t(bytes.size()), timeout);
    }
    uint32_t poll(uint32_t port, std::vector<uint8_t>& bytes) {
        return message(task, port, bytes.data(), uint32_t(bytes.size()), 0);
    }
};
} // namespace iuwp
