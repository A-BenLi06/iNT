// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace iuwp {
struct CloseIpcHandle {
    void operator()(HANDLE h) const { CloseHandle(h); }
};
using IpcHandle = std::unique_ptr<void, CloseIpcHandle>;

struct SharedEntry {
    IpcHandle section;
    std::shared_ptr<void> view;
    uint32_t length, protection;

    static std::shared_ptr<SharedEntry> map(IpcHandle section, uint32_t length, uint32_t protection) {
        if (!section || !length || length > (64u << 20) || (protection != 1 && protection != 3)) return {};
        auto data = MapViewOfFile(section.get(), protection & 2 ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, length);
        if (!data) return {};
        return std::make_shared<SharedEntry>(SharedEntry{
            std::move(section), {data, UnmapViewOfFile}, length, protection});
    }
};

struct BootAudit {
    uint32_t pid = 0, uid = 0, gid = 0, version = 0;

    std::array<uint32_t, 8> token() const {
        // System Mode models equal real/effective IDs and has no BSM login session.
        return {UINT32_MAX, uid, gid, uid, gid, pid, 0, version};
    }
};
static_assert(sizeof(BootAudit) == 4 * sizeof(uint32_t));

struct BootstrapEndpoint {
    IpcHandle input, output;
    uint32_t name = 0;
    // The worker's Mach task outlives an individual guest address space.
    std::shared_ptr<void> attached{};
    uint32_t second = 0;
};

struct NotificationEndpoint {
    BootstrapEndpoint endpoint;
    BootAudit identity;

    static bool validIdentity(BootAudit audit) {
        return audit.pid > 1 && audit.pid <= INT32_MAX && audit.version && audit.version <= INT32_MAX &&
               audit.uid == 501 && audit.gid == 501;
    }
};

struct NotificationGrant {
    NotificationEndpoint client;
    // The supervisor owns the lease. Only client is inherited by the app.
    std::unique_ptr<void, void (*)(void*)> lease{nullptr, nullptr};
};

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
    uint32_t (*named)(void*, const char*, size_t, uint32_t) = nullptr;
    std::vector<std::string> extraServices;
    static bool applicationService(std::string_view name) {
        return !name.empty() && name.size() < 128 && name != "com.apple" &&
               !name.starts_with("com.apple.") &&
               name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") ==
                   std::string_view::npos;
    }
    uint32_t (*bootCopy)(void*, uint32_t, HANDLE, HANDLE, uint32_t, uint32_t, uint32_t, uint32_t) = nullptr;
    uint32_t (*bootCopyPair)(void*, uint32_t, HANDLE, HANDLE, uint32_t, uint32_t,
                             uint32_t, uint32_t, uint32_t, uint32_t*) = nullptr;
    void (*bootAudit)(const void*, BootAudit*) = nullptr;

    static BootstrapEndpoint copyInherited(auto grant) {
        HANDLE input, output;
        if (!CreatePipe(&input, &output, nullptr, 0)) return {};
        IpcHandle parentInput(input), childOutput(output);
        if (!CreatePipe(&input, &output, nullptr, 0)) return {};
        IpcHandle childInput(input), parentOutput(output);
        auto name = grant(parentInput.release(), parentOutput.release());
        if (!name) return {};
        return {std::move(childInput), std::move(childOutput), name};
    }

    static HMODULE loadBridge() {
        return LoadLibraryExW(L"iuwp_phase3.dll", nullptr,
                              LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    }
    // A private dispatcher may need to detach after its parent task object
    // closes. Retain one DLL reference until this Windows process exits.
    static HMODULE bootBridge() {
#if defined(__x86_64__) || defined(_M_X64)
        static HMODULE bridge = loadBridge();
        return bridge;
#else
        return nullptr;
#endif
    }
    bool bind(HMODULE dll) {
        close = std::bit_cast<decltype(close)>(GetProcAddress(dll, "phase3_close"));
        control = std::bit_cast<decltype(control)>(GetProcAddress(dll, "phase3_v2_control"));
        message = std::bit_cast<decltype(message)>(GetProcAddress(dll, "phase3_v3_message"));
        section = std::bit_cast<decltype(section)>(GetProcAddress(dll, "phase3_section"));
        releaseSection = std::bit_cast<decltype(releaseSection)>(GetProcAddress(dll, "phase3_release_section"));
        bootCopyPair = std::bit_cast<decltype(bootCopyPair)>(GetProcAddress(dll, "phase3_boot_copy_send_v4"));
        return close && control && message && section && releaseSection;
    }
public:
    std::string service;
    SessionIpc() {
#if defined(_WIN64) && (defined(__x86_64__) || defined(_M_X64))
        if (!GetEnvironmentVariableW(L"WSM_SESSION", nullptr, 0)) return;
        char key[128];
        auto n = GetEnvironmentVariableA("IUWP_IPC_SERVICE", key, sizeof key);
        if (n && n < sizeof key && applicationService(std::string_view(key, n))) service.assign(key, n);
        char routes[2048];
        n = GetEnvironmentVariableA("IUWP_IPC_SERVICES", routes, sizeof routes);
        if (!n || n >= sizeof routes) return;
        std::string_view selected(routes, n);
        while (!selected.empty()) {
            auto separator = selected.find(',');
            auto name = selected.substr(0, separator);
            if (!applicationService(name) || extraServices.size() == 16) {
                extraServices.clear();
                return;
            }
            extraServices.emplace_back(name);
            if (separator == std::string_view::npos) break;
            selected.remove_prefix(separator + 1);
        }
#endif
    }
    SessionIpc(const SessionIpc&) = delete;
    std::shared_ptr<void> attached;
    ~SessionIpc() {
        if (task && !attached) close(task);
    }
    bool hasServices() const { return !service.empty() || !extraServices.empty(); }
    bool routes(std::string_view name) const {
        return !name.empty() && (name == service ||
               std::find(extraServices.begin(), extraServices.end(), name) != extraServices.end());
    }
    bool connect() {
        if (task || module || !hasServices()) return task && !lost();
        auto dll = loadBridge();
        if (!dll) return false;
        module = std::shared_ptr<void>(dll, FreeLibrary);
        auto open = std::bit_cast<void*(*)()>(GetProcAddress(dll, "phase3_open"));
        named = std::bit_cast<decltype(named)>(GetProcAddress(dll, "phase3_named_service"));
        if (!extraServices.empty() && !named) return false;
        if (open && bind(dll)) task = open();
        return task != nullptr;
    }
    bool bootRoot(BootAudit identity) {
        if (task) return bootCopy && !lost();
        auto dll = bootBridge();
        if (module || hasServices() || !dll) return false;
        auto root = std::bit_cast<void*(*)(uint32_t, uint32_t, uint32_t, uint32_t)>(GetProcAddress(dll, "phase3_boot_root_v3"));
        bootCopy = std::bit_cast<decltype(bootCopy)>(GetProcAddress(dll, "phase3_boot_copy_send_v3"));
        bootAudit = std::bit_cast<decltype(bootAudit)>(GetProcAddress(dll, "phase3_boot_received_audit_v2"));
        if (!root || !bootCopy || !bootAudit || !bind(dll)) return false;
        module = std::shared_ptr<void>(dll, [](void*) {});
        task = root(identity.pid, identity.uid, identity.gid, identity.version);
        return task != nullptr;
    }
    bool bootChild(BootstrapEndpoint& endpoint) {
        auto dll = bootBridge();
        if (task || module || hasServices() || !dll) return false;
        auto attach = std::bit_cast<void*(*)(HANDLE, HANDLE, uint32_t)>(GetProcAddress(dll, "phase3_boot_attach"));
        bootAudit = std::bit_cast<decltype(bootAudit)>(GetProcAddress(dll, "phase3_boot_received_audit_v2"));
        if (!attach || !bootAudit || !bind(dll)) return false;
        module = std::shared_ptr<void>(dll, [](void*) {});
        if (!endpoint.attached) {
            auto child = attach(endpoint.input.release(), endpoint.output.release(), endpoint.name);
            if (!child) return false;
            endpoint.attached.reset(child, close);
        }
        attached = endpoint.attached;
        task = attached.get();
        return task != nullptr;
    }
    BootstrapEndpoint copyBootstrap(uint32_t name, BootAudit identity, uint32_t second = 0) {
        if (!bootCopy || !task || (second && !bootCopyPair)) return {};
        uint32_t alias = 0;
        auto child = copyInherited([&](HANDLE input, HANDLE output) {
            if (second)
                return bootCopyPair(task, name, input, output, identity.pid, identity.uid, identity.gid,
                                    identity.version, second, &alias);
            return bootCopy(task, name, input, output, identity.pid, identity.uid, identity.gid, identity.version);
        });
        if (second && !alias) return {};
        child.second = alias;
        return child;
    }
    NotificationGrant copyNotificationService(uint32_t sendRight, BootAudit identity) {
        if (!bootCopy || !task || !NotificationEndpoint::validIdentity(identity)) return {};
        using Grant = uint32_t (*)(void*, uint32_t, HANDLE, HANDLE, uint32_t, uint32_t, uint32_t, uint32_t, void**);
        auto dll = bootBridge();
        auto grant = std::bit_cast<Grant>(GetProcAddress(dll, "phase3_boot_grant_service_v1"));
        auto revoke = std::bit_cast<void (*)(void*)>(GetProcAddress(dll, "phase3_boot_revoke_service_v1"));
        if (!grant || !revoke) return {};
        void* lease = nullptr;
        auto endpoint = copyInherited([&](HANDLE input, HANDLE output) {
            return grant(task, sendRight, input, output, identity.pid, identity.uid, identity.gid, identity.version, &lease);
        });
        return {{std::move(endpoint), identity}, {lease, revoke}};
    }
    bool bootSession() const { return task && bootAudit; }
    // Only the bridge with the paired grant ABI exports the queue-depth
    // operation. Older v3 bridges can continue to poll a single right.
    bool queuedReceives() const { return bootSession() && bootCopyPair; }
    static bool bootExec(BootstrapEndpoint& endpoint, uint32_t version) {
        auto dll = bootBridge();
        if (!dll || !endpoint.attached) return false;
        auto change = std::bit_cast<uint32_t(*)(void*, uint32_t)>(GetProcAddress(dll, "phase3_boot_exec"));
        return change && !change(endpoint.attached.get(), version);
    }
    BootAudit lastBootAudit() const {
        BootAudit audit;
        bootAudit(task, &audit);
        return audit;
    }
    enum Action : uint32_t { allocate = 1, publish, lookup, destroy, insert, release, type, limit, pid, senders, sender, checkIn, disconnected, generation, queuedMessages };
    bool lost() { return task && call(disconnected) == 1; }
    uint32_t call(Action op, uint32_t port = 0, uint32_t arg = 0) {
        return control(task, op, port, arg);
    }
    uint32_t servicePort(std::string_view name, bool listener) {
        if (name == service) return call(listener ? checkIn : lookup);
        return named ? named(task, name.data(), name.size(), listener) : 0;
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
