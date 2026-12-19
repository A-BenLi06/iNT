// Dedicated Windows process for the sysroot's trustd. The host keeps all
// Mach rights, deadlines and ordering in the existing per-client Channel.
#pragma once
#include "trust_service.hpp"
#include "trust_bootstrap.hpp"
#include <windows.h>
#include <bit>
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

// Use a dedicated WSM namespace when its matching x64 bridge is installed.
// Never join the app's ambient session or downgrade after a transport error.
class MachRoute {
    void* route = nullptr;
    void (*close)(void*) = nullptr;
    uint32_t (*exchange)(void*, const uint8_t*, uint32_t, uint8_t*, uint32_t*) = nullptr;
    uint32_t (*callerPid)(const void*) = nullptr;
    bool worker, trace;

    static HMODULE library() {
        // Keep the bridge loaded for the private pipe dispatchers.
        static auto dll = LoadLibraryExW(L"iuwp_phase3.dll", nullptr,
            LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        return dll;
    }
    bool bind(HMODULE dll) {
        close = std::bit_cast<decltype(close)>(GetProcAddress(dll, "phase3_trust_close"));
        exchange = std::bit_cast<decltype(exchange)>(GetProcAddress(dll, "phase3_trust_exchange"));
        return close && exchange;
    }
public:
    struct SharedClient { HANDLE input, output; uint32_t pid; };
    MachRoute(bool worker, bool trace) : worker(worker), trace(trace) {}
    MachRoute(const MachRoute&) = delete;
    ~MachRoute() { if (route) close(route); }
    bool open(HANDLE input, HANDLE output, bool scoped = false) {
        if (auto dll = library(); dll && bind(dll)) {
            if (scoped) {
                auto start = std::bit_cast<void*(*)(HANDLE, HANDLE)>(
                    GetProcAddress(dll, "phase3_trust_open_shared_client"));
                if (start) {
                    route = start(input, output);
                    return route != nullptr;
                }
            } else {
                auto start = std::bit_cast<void*(*)(HANDLE, HANDLE, uint32_t)>(
                    GetProcAddress(dll, "phase3_trust_open"));
                if (start) {
                    route = start(input, output, worker);
                    return route != nullptr;
                }
            }
        }
        CloseHandle(input);
        CloseHandle(output);
        return false;
    }
    bool openShared(SharedClient a, SharedClient b, HANDLE control, HANDLE report) {
        if (auto dll = library(); dll && bind(dll)) {
            auto start = std::bit_cast<void*(*)(HANDLE, HANDLE, uint32_t, HANDLE, HANDLE, uint32_t, HANDLE, HANDLE)>(
                GetProcAddress(dll, "phase3_trust_open_shared_v2"));
            callerPid = std::bit_cast<decltype(callerPid)>(GetProcAddress(dll, "phase3_trust_caller_pid"));
            if (start && callerPid) {
                route = start(a.input, a.output, a.pid, b.input, b.output, b.pid, control, report);
                return route != nullptr;
            }
        }
        for (auto handle : {a.input, a.output, b.input, b.output, control, report}) CloseHandle(handle);
        return false;
    }
    bool call(const std::vector<uint8_t>& send, std::vector<uint8_t>& receive, uint32_t* pid = nullptr) {
        if (!route || send.size() > Channel::maxBytes) return false;
        receive.resize(Channel::maxBytes);
        uint32_t info[3]{};
        auto size = exchange(route, send.data(), uint32_t(send.size()), receive.data(), info);
        if (!size || size > receive.size()) return false;
        receive.resize(size);
        if (pid) {
            if (!callerPid || !(*pid = callerPid(route))) return false;
        }
        if (trace) std::fprintf(stderr, " trustd mach=%s task=%u sender=%u receive=%x bytes=%u\n",
                                worker ? "request" : "reply", info[0], info[1], info[2], size);
        return true;
    }
};

class Worker {
    struct Close { void operator()(HANDLE h) const { CloseHandle(h); } };
    using Handle = std::unique_ptr<void, Close>;
    Channel channel;
    Handle job, scopedInput, scopedOutput;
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
        bool mach = false;
#if defined(__x86_64__) || defined(_M_X64)
        mach = std::filesystem::exists(std::filesystem::path(exe).parent_path() / L"iuwp_phase3.dll");
#endif
        auto cmd = L"iuwp --trust-worker " + std::to_wstring(GetCurrentProcessId()) + L" " +
            std::to_wstring(uintptr_t(input.get())) + L" " + std::to_wstring(uintptr_t(output.get())) +
            L" \"" + (root / L".").wstring() + (trace ? L"\" 1" : L"\" 0");
        if (mach) cmd += L" --mach";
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
        startRelay(mach, trace, std::move(send), std::move(receive));
    }
    void startRelay(bool mach, bool trace, Handle send, Handle receive, bool scoped = false) {
        relay = std::thread([this, mach, trace, scoped, tx=std::move(send), rx=std::move(receive)]() mutable {
            MachRoute route(false, trace);
            if (mach && !route.open(rx.release(), tx.release(), scoped)) {
                channel.close();
                return;
            }
            std::vector<uint8_t> body;
            while (channel.receive(std::move(body))) {
                bool ok = mach ? route.call(channel.request, body) :
                    sendBody(tx.get(), channel.request) && readBody(rx.get(), body);
                if (!ok || !validateReply(body)) break;
            }
            channel.close();
        });
    }
public:
    Worker() = default;
    Worker(HANDLE input, HANDLE output) : scopedInput(input), scopedOutput(output) {}

    Channel& start(const std::filesystem::path& root, bool trace) {
        if (!relay.joinable() && !channel.closed()) {
            try {
                if (scopedInput) startRelay(true, trace, std::move(scopedOutput), std::move(scopedInput), true);
                else spawn(root, trace);
            }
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
