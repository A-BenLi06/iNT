// Dedicated Windows process for the sysroot's trustd. The host keeps all
// Mach rights, deadlines and ordering in the existing per-client Channel.
#pragma once
#include "trust_service.hpp"
#include "trust_bootstrap.hpp"
#include <windows.h>
#include <filesystem>
#include <memory>
#include <thread>

namespace iuwp::trust {
inline bool readExact(HANDLE input, void* data, DWORD remaining) {
    auto p = static_cast<uint8_t*>(data);
    while (remaining) {
        DWORD n = 0;
        if (!ReadFile(input, p, remaining, &n, nullptr) || !n) return false;
        remaining -= n;
        p += n;
    }
    return true;
}
inline bool readBody(HANDLE input, std::vector<uint8_t>& body) {
    DWORD n = 0;
    if (!readExact(input, &n, sizeof n) || !n || n > Channel::maxBytes) return false;
    body.resize(n);
    return readExact(input, body.data(), n);
}
inline bool sendBody(HANDLE output, const std::vector<uint8_t>& body) {
    if (body.empty() || body.size() > Channel::maxBytes) return false;
    DWORD n = static_cast<DWORD>(body.size()), sent = 0;
    return WriteFile(output, &n, sizeof n, &sent, nullptr) && sent == sizeof n &&
           WriteFile(output, body.data(), n, &sent, nullptr) && sent == n;
}

class Worker {
    struct Close { void operator()(HANDLE h) const { CloseHandle(h); } };
    using Handle = std::unique_ptr<void, Close>;
    Channel channel;
    Handle job;
    std::thread relay;

    static void check(bool ok) {
        if (!ok) throw std::system_error(GetLastError(), std::system_category());
    }
    static Handle inherit(HANDLE h) {
        HANDLE copy = nullptr;
        check(DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &copy,
                              0, TRUE, DUPLICATE_SAME_ACCESS));
        return Handle(copy);
    }
    void spawn(const std::filesystem::path& root, bool trace) {
        HANDLE a, b;
        check(CreatePipe(&a, &b, nullptr, 0));
        Handle request(a), send(b);
        check(CreatePipe(&a, &b, nullptr, 0));
        Handle receive(a), reply(b);
        auto input = inherit(request.get()), output = inherit(reply.get());
        Handle log;
        if (trace && GetStdHandle(STD_ERROR_HANDLE) && GetStdHandle(STD_ERROR_HANDLE) != INVALID_HANDLE_VALUE)
            log = inherit(GetStdHandle(STD_ERROR_HANDLE));

        // Assign at creation so a crashing app cannot orphan its daemon.
        job.reset(CreateJobObjectW(nullptr, nullptr));
        check(bool(job));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        check(SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits));
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
        std::vector<uint8_t> storage(size);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        check(InitializeProcThreadAttributeList(list, 2, 0, &size));
        std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
            cleanup(list, DeleteProcThreadAttributeList);
        HANDLE handles[] = {input.get(), output.get(), log.get()};
        check(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                        handles, sizeof(HANDLE) * (log ? 3 : 2), nullptr, nullptr));
        HANDLE owner = job.get();
        channel.onStop = [owner] { TerminateJobObject(owner, 1); };
        check(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                        &owner, sizeof owner, nullptr, nullptr));

        std::wstring exe(32768, 0);
        auto n = GetModuleFileNameW(nullptr, exe.data(), DWORD(exe.size()));
        check(n && n < exe.size());
        exe.resize(n);
        auto cmd = L"iuwp --trust-worker " + std::to_wstring(GetCurrentProcessId()) + L" " +
            std::to_wstring(uintptr_t(input.get())) + L" " + std::to_wstring(uintptr_t(output.get())) +
            L" \"" + (root / L".").wstring() + (trace ? L"\" 1" : L"\" 0");
        // No app environment, inherited WSM endpoint or app file handles.
        std::wstring env = L"SystemRoot=";
        wchar_t system[MAX_PATH];
        n = GetSystemWindowsDirectoryW(system, MAX_PATH);
        check(n && n < MAX_PATH);
        env += system;
        env.push_back(0);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdError = log.get();
        startup.lpAttributeList = list;
        PROCESS_INFORMATION process{};
        check(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                             EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                             env.data(), system, &startup.StartupInfo, &process));
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        if (trace) std::fprintf(stderr, " trustd client=%lu worker=%lu\n", GetCurrentProcessId(), process.dwProcessId);
        relay = std::thread([this, tx=std::move(send), rx=std::move(receive)] {
            std::vector<uint8_t> body;
            while (channel.receive(std::move(body))) {
                if (!sendBody(tx.get(), channel.request) || !readBody(rx.get(), body) || !validateReply(body)) break;
            }
            channel.close();
        });
    }
public:
    Channel& start(const std::filesystem::path& root, bool trace) {
        if (!relay.joinable() && !channel.closed()) {
            try { spawn(root, trace); }
            catch (const std::exception& e) {
                if (trace) std::fprintf(stderr, "trustd start failed: %s\n", e.what());
                channel.close();
                job.reset();
            }
        }
        return channel;
    }
    ~Worker() {
        channel.close();
        job.reset(); // Closing the child's pipes also releases a blocked relay.
        if (relay.joinable()) relay.join();
    }
};
}
