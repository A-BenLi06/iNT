#pragma once
#include "image.hpp"
#include "cache.hpp"
#include "ports.hpp"
#include "workqueue.hpp"
#include "ulock.hpp"
#include "sysctl.hpp"
#include "files.hpp"
#include "network.hpp"
#include "codesign.hpp"
#include "system_process.hpp"
#include "proc_info.hpp"
#include "detached_signing.hpp"
#include "spawn_abi.hpp"
#include "kernel/commpage.h"
#include <bcrypt.h>
#include <array>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <thread>

namespace iuwp {
// XNU kern_exec.c hashes a per-boot salt, the NUL-terminated session UUID
// and the executable's 20-byte CodeDirectory hash. One host owns one boot.
inline std::string executableBootHash(Bytes file) {
    auto signature = codesign::signature(file);
    if (!signature) return {};
    auto cd = codesign::directory(file.subspan(signature->dataoff, signature->datasize));
    if (cd.empty()) return {};
    static const auto session = [] {
        std::array<uint8_t, 4 + 37 + 20> input{};
        uint8_t uuid[16];
        if (!randomBytes(input.data(), 4) || !randomBytes(uuid, sizeof uuid))
            throw std::runtime_error("cannot initialize boot session");
        uuid[6] = (uuid[6] & 15) | 0x40;
        uuid[8] = (uuid[8] & 63) | 0x80;
        size_t pos = 4;
        constexpr char hex[] = "0123456789ABCDEF";
        for (size_t i = 0; i < sizeof uuid; ++i) {
            if (i == 4 || i == 6 || i == 8 || i == 10) input[pos++] = '-';
            input[pos++] = hex[uuid[i] >> 4];
            input[pos++] = hex[uuid[i] & 15];
        }
        return input;
    }();
    auto input = session;
    uint8_t digest[32];
    auto sha256 = [&](Bytes bytes) {
        if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(bytes.data()),
                       ULONG(bytes.size()), digest, sizeof digest) < 0)
            throw std::runtime_error("cannot hash guest image");
    };
    sha256(cd);
    std::copy_n(digest, 20, input.end() - 20);
    sha256(input);
    std::string result = "executable_boothash=";
    constexpr char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < 20; ++i) {
        result += hex[digest[i] >> 4];
        result += hex[digest[i] & 15];
    }
    return result;
}

class Memory {
public:
    virtual void map(uint64_t base, uint64_t length, unsigned prot, Bytes data) = 0;
    virtual void unmap(uint64_t base, uint64_t length) = 0;
    virtual void protect(uint64_t base, uint64_t length, unsigned prot) = 0;
    virtual void read(uint64_t base, void* data, size_t length) = 0;
    virtual void write(uint64_t base, const void* data, size_t length) = 0;
    virtual bool onStack(uint64_t, uint64_t) const { return false; }
    virtual bool hasThreadPointer() const { return false; }
    virtual bool canMapGuestCode() const { return false; }
    virtual bool canPageIn() const { return false; }
    virtual bool supportsSharedFiles() const { return false; }
    virtual void mapShared(uint64_t, uint64_t, unsigned, void*) {
        throw std::runtime_error("shared file mapping unavailable");
    }
    virtual bool supportsPthreads() const { return false; }
    virtual bool supportsChildWait() const { return false; }
    virtual void threadPointer(uint64_t) { throw std::runtime_error("guest TLS unavailable"); }
    virtual ~Memory() = default;
};

class Process {
    friend class Workqueue;
    friend class Ulocks;
    friend class Ports;
    friend class Sysctls;
    friend class Network;
    friend class Necp;
    friend class LegacyQueue;
    Sysctls sysctls;
    Ports ports;
    uint32_t sessionId = 0, groupId = 0;
    Mounts::Login login{};
    Files files;
    VnodeMonitor vnodes;
    Network network;
    struct Page {
        unsigned prot, maximum;
        bool releasable, media = false;
        std::shared_ptr<Files::Media> source{};
        std::shared_ptr<uint32_t> purgeState{};
        std::shared_ptr<void> view{};
        bool permanent = false;
        bool charged = false;
    };
    Memory& memory;
    Workqueue work;
    Ulocks locks;
    size_t current = 0;
    std::shared_ptr<system_process::Table> children;
    struct Coalition {
        uint32_t flags;
        bool terminated = false;
        int64_t logicalWriteLimit = -1;
        std::array<char, 32> name{}; // THREAD_GROUP_MAXNAME
    };
    std::map<uint64_t, Coalition> coalitions;
    Mounts::Membership membership{};
    std::optional<Mounts::Credentials> credentials;
    uint32_t portHardLimit = 0;
    uint32_t* dirtyStatus = nullptr;
    bool foregroundApplication = false;
    uint64_t nextCoalition = 2; // COALITION_ID_KERNEL is reserved.
    std::filesystem::path processRoot;
    const Mounts* application = nullptr;
    std::shared_ptr<const codesign::BootTrust> processTrust;
    std::optional<Mounts::Signing> processSigning;
    bool allowLowSpaceWrites = false;
    uint64_t childInstructions = 0;
    uint32_t childTimeout = 0;
    std::function<Result(Mounts::Exec)> replaceImage;
    std::filesystem::path systemData;
    struct ThreadState {
        uint64_t tsd = 0, qos = 0, stack = 0;
        uint32_t port = 0;
        uint64_t workInterval = 0, identifier = 0;
        std::array<char, 64> name{}; // XNU MAXTHREADNAMESIZE, including the terminator
        uint32_t signalMask = 0;
        bool bsdSemaphore = false, signalWait = false;
        std::optional<Args> childWait;
    };
    // Workqueue slots retain their stack and TLS between upcalls. Ordinary
    // pthreads use a separate range and bring their own libpthread stack.
    static constexpr size_t firstPthread = 33;
    std::array<ThreadState, firstPthread + 32> threads{};
    uint64_t nextThreadId = firstPthread + 1;
    size_t pendingPthread = 0;
    Args pthreadArguments{};
    bool retired = false;
    uint64_t nextInterval = 0x10000;
    uint64_t nextInstance = 1;
    std::set<uint64_t> liveInstances;

    // XNU sys_work_interval.c and work_interval.h. Like ioswine workinterval.c,
    // treat frame timing as advisory. Keep the owner and lifetime in the guest
    // without changing the scheduling policy of the Windows thread.
    Result workInterval(const Args& a) {
        using namespace idroid::darwin;
        constexpr uint32_t destroy = 2, notify = 3, create2 = 4;
        constexpr uint32_t start = 6, update = 7, finish = 8;
        constexpr uint32_t caClient = 0x30000000;
        auto& owned = threads[current].workInterval;
        switch (uint32_t(a[0])) {
        case create2: {
            struct Params { uint64_t id; uint32_t port, flags; } params{};
            static_assert(sizeof(params) == 16);
            if (a[1] || !a[2] || a[3] < sizeof(params)) return {EINVAL_, true};
            if (!copyIn(a[2], &params, sizeof(params))) return {EFAULT_, true};
            // UIKit's CA_CLIENT interval is task-unique and joined by its
            // creator. A joinable interval would need a transferable port.
            if (params.flags != caClient) return {ENOTSUP_, true};
            for (const auto& t : threads)
                if (t.workInterval) return {EALREADY_, true};
            if (!accessible(a[2], sizeof(params), 2)) return {EFAULT_, true};
            params.id = nextInterval++;
            params.port = 0;
            memory.write(a[2], &params, sizeof(params));
            owned = params.id;
            return {0};
        }
        case notify: {
            struct Notification {
                uint64_t start, finish, deadline, nextStart;
                uint32_t flags, createFlags;
            } note{};
            static_assert(sizeof(note) == 40);
            if (!a[1] || !a[2] || a[3] < sizeof(note)) return {EINVAL_, true};
            if (!copyIn(a[2], &note, sizeof(note))) return {EFAULT_, true};
            if (owned != a[1]) return {EINVAL_, true};
            return {0};
        }
        case start: case update: case finish: {
            // iOS 27.3 libsystem_kernel work_interval_instance_* uses a
            // 96-byte block. Only write the new instance ID, retaining the
            // caller's timing, complexity and private telemetry fields.
            struct Instance { uint64_t interval, id, payload[10]; } instance{};
            static_assert(sizeof(instance) == 96);
            if (!a[1] || owned != a[1] || !a[2] || a[3] < sizeof(instance)) return {EINVAL_, true};
            if (!copyIn(a[2], &instance, sizeof(instance))) return {EFAULT_, true};
            if (instance.interval != owned) return {EINVAL_, true};
            if (uint32_t(a[0]) == start) {
                if (instance.id) return {EINVAL_, true};
                if (!accessible(a[2], sizeof(instance), 2)) return {EFAULT_, true};
                if (liveInstances.size() >= 16384) return {ENOMEM_, true};
                instance.id = nextInstance++;
                memory.write(a[2] + sizeof(uint64_t), &instance.id, sizeof(instance.id));
                liveInstances.insert(instance.id);
            } else {
                auto it = liveInstances.find(instance.id);
                if (it == liveInstances.end()) return {EINVAL_, true};
                if (uint32_t(a[0]) == finish) liveInstances.erase(it);
            }
            return {0};
        }
        case destroy:
            if (!a[1] || a[2] || owned != a[1]) return {EINVAL_, true};
            liveInstances.clear();
            owned = 0;
            return {0};
        default: return {ENOTSUP_, true};
        }
    }
    ProcUniqueInfo uniqueInfo;
    std::string executablePath;
    struct ThreadRegistration {
        uint64_t threadStart = 0, workqueueStart = 0, size = 0;
        uint32_t tsdOffset = 0, portOffset = 0;
    } thread;

    // iDroid kernel/threads.cpp bsdthread_create. libpthread supplies the
    // stack, pthread_t and entry trampoline in the custom-start ABI.
    Result createPthread(const Args& a) {
        using namespace idroid::darwin;
        constexpr uint32_t custom = 0x01000000, suspended = 0x20000000, tsdSet = 0x10000000;
        if (!memory.supportsPthreads()) return {ENOSYS_, true};
        auto flags = uint32_t(a[4]);
        if (!thread.size || !(flags & custom) || !a[0] || a[2] < 16 || (a[2] & 15))
            return {EINVAL_, true};
        if (flags & suspended) return {ENOTSUP_, true};
        if (!accessible(a[2] - 16, 16, 3) ||
            !accessible(a[3], uint64_t(thread.tsdOffset) + thread.portOffset + 8, 3)) return {EFAULT_, true};
        if (atThreadLimit()) return {EAGAIN_, true};
        size_t index = firstPthread;
        while (index < threads.size() && threads[index].tsd) ++index;
        if (index == threads.size()) return {EAGAIN_, true};
        uint64_t port = ports.createThreadPort();
        if (!port) return {EAGAIN_, true};
        auto& state = threads[index];
        state.identifier = nextThreadId++;
        state.signalMask = threads[current].signalMask;
        state.port = uint32_t(port);
        state.tsd = a[3] + thread.tsdOffset;
        state.qos = flags & 0x00ffffff;
        memory.write(state.tsd + thread.portOffset, &port, sizeof port);
        pthreadArguments = {a[3], port, a[0], a[1], a[2], flags | tsdSet};
        pendingPthread = index;
        return {a[3]};
    }

    Result terminatePthread(const Args& a) {
        using namespace idroid::darwin;
        // dispatch_main can retire the initial pthread while workers continue.
        // Workqueue threads return through workq_kernreturn instead.
        if (!memory.supportsPthreads() || (current && current < firstPthread)) return {ENOSYS_, true};
        if (a[2] && !ports.isSelfThread(uint32_t(a[2]))) return {EINVAL_, true};
        if (a[0] && a[1]) machChange({idroid::ipc::kTaskName, a[0], a[1]}, true);
        if (a[3]) ports.trap(*this, idroid::gen::M_semaphore_signal_trap, {a[3]});
        ports.retireThreadPort();
        threads[current] = {};
        retired = true;
        return {0};
    }

    Result registerThread(const Args& a) {
        using namespace idroid::darwin;
        // Darwin _pthread_registration_data is packed. The stack hint
        // immediately follows three 32-bit offsets.
        std::array<uint8_t, 56> data{};
        if (thread.size || !a[0] || !a[1] || a[2] < 8 || a[2] > maxMapped || a[4] < data.size())
            return {EINVAL_, true};
        if (!copyIn(a[3], data.data(), data.size())) return {EFAULT_, true};
        if (field<uint64_t>(data.data()) != a[4]) return {EINVAL_, true};
        auto tsdOffset = field<uint32_t>(data.data() + 24);
        auto portOffset = field<uint32_t>(data.data() + 32);
        if (uint64_t(tsdOffset) + portOffset + 8 > a[2]) return {EINVAL_, true};
        // XNU task_compute_main_thread_qos starts APP_DEFAULT at
        // THREAD_QOS_USER_INTERACTIVE. Encode it as a libpthread priority.
        uint64_t mainPriority = (1u << (foregroundApplication ? 13 : 11)) | 0xff;
        uint64_t hint = stackBottom;
        std::memcpy(data.data() + 16, &mainPriority, 8);
        std::memcpy(data.data() + 36, &hint, 8);
        constexpr uint32_t firstFit = 0;
        std::memcpy(data.data() + 44, &firstFit, 4);
        if (!copyOut(a[3], data.data(), data.size())) return {EFAULT_, true};
        // ARM64e libpthread registers signed C entry points. The kernel
        // starts the CPU directly at these PCs, without a guest BLRAA.
        auto entry = [&](uint64_t pc) {
            return cache && cache->auth ? cache->auth->authenticate(pc, 0, 0) : pc;
        };
        thread = {entry(a[0]), entry(a[1]), a[2], tsdOffset, portOffset};
        threads[current].qos = mainPriority;
        // Fine priorities, thread control, set-self, maintenance and default QoS.
        constexpr unsigned dispatchFunction = 1, directKevent = 0x40, workloop = 0x80;
        return {0x4000001eu | (memory.hasThreadPointer() ? dispatchFunction | directKevent | workloop : 0u)};
    }
    std::shared_ptr<SharedCache> cache;
    uint64_t stackBottom = 0;
    std::map<uint64_t, Page> pages;
    // Framework pages faulted in from dyld have their own bounded backing
    // store. Loading a framework must not consume the application's heap
    // allowance. Cache mappings are non-releasable for this process.
    static constexpr size_t dyldCachePages = (512ull << 20) / kPage;
    size_t cachePages = 0, cachePageLimit = maxMapped / kPage;
    // Charge every page in a resilient file mapping, including cold pages.
    // Replacing a resource with writable memory must still fit the heap.
    size_t mediaPages = 0;
    size_t loadedMediaPages = 0;
    size_t chargedPages = 0;
    void chargePrivate(uint64_t address, Page& page) {
        if (!membership.memoryLimitMB || page.charged || page.media || page.view ||
            (cache && cache->overlaps(address, kPage))) return;
        if (chargedPages >= (uint64_t(membership.memoryLimitMB) << 20) / kPage)
            throw std::runtime_error("guest exceeded private memory footprint limit");
        page.charged = true;
        ++chargedPages;
    }
    uint64_t mediaAvailable(size_t replaced = 0) const {
        return maxMapped - (mediaPages - replaced) * kPage;
    }
    uint64_t privateAvailable(size_t replaced = 0) const {
        uint64_t budget = ports.kernel.memorySize;
        // With CPU page tracking, charge private writes separately from
        // virtual reservations. Keep the host mapping cap in both modes.
        if (membership.memoryLimitMB && !memory.canPageIn())
            budget = std::min(budget, uint64_t(membership.memoryLimitMB) << 20);
        auto used = (pages.size() - cachePages - mediaPages - replaced) * kPage;
        return used >= budget ? 0 : budget - used;
    }
    // dyld changes permissions for entire cache segments during dlopen.
    // Keep overrides private to this process, outside the resident page set.
    std::map<uint64_t, Page> pendingCache;

    bool cachePage(uint64_t base, Page& page) const {
        if (!cache) return false;
        if (auto it = pendingCache.find(base); it != pendingCache.end()) {
            page = it->second;
            return true;
        }
        page.releasable = false;
        return cache->permissions(base, page.prot, page.maximum);
    }

    void reserve(uint64_t base, uint64_t size, unsigned prot, Bytes data, bool releasable,
                 unsigned maximum = 0, std::shared_ptr<Files::Media> media = {},
                 std::shared_ptr<void> view = {}) {
        if (size > (media ? mediaAvailable() : privateAvailable()))
            throw std::runtime_error("process exceeds memory budget");
        auto next = pages.lower_bound(base);
        if (next != pages.end() && next->first < base + size)
            throw std::runtime_error("overlapping guest mapping");
        if (view) memory.mapShared(base, size, prot, view.get());
        else if (!media) memory.map(base, size, prot, data);
        for (auto p = base; p < base + size; p += kPage) {
            Page page{prot, maximum ? maximum : prot, releasable, bool(media), media};
            // A subsequent remap can start in the middle of a file view.
            if (view) page.view = {view, static_cast<uint8_t*>(view.get()) + (p - base)};
            pages.emplace(p, std::move(page));
        }
        if (media) mediaPages += size / kPage;
    }

    // Both CPU loads and syscall copyin must see the same bytes. Leave cold
    // pages unmapped so partial unmaps never copy a whole file in Unicorn.
    void loadMedia(uint64_t address, Page& page) {
        auto source = std::move(page.source);
        std::array<uint8_t, kPage> data;
        auto count = source->readPage(address, data.data());
        memory.map(address, kPage, page.prot, Bytes(data.data(), count));
        ++loadedMediaPages;
        if (ports.trace && (loadedMediaPages == 1 || loadedMediaPages % 64 == 0))
            std::fprintf(stderr, " media_resident=%zu media_reserved=%zu\n", loadedMediaPages, mediaPages);
    }

    // The VM can contain holes and unpopulated resource pages. Only pass
    // contiguous ranges with physical backing to the memory backend.
    template<class F>
    void residentRuns(uint64_t base, uint64_t end, F apply, bool splitByProtection = false) {
        auto it = pages.lower_bound(base), last = pages.lower_bound(end);
        while (it != last) {
            if (it->second.source) {
                ++it;
                continue;
            }
            auto start = it->first, stop = start;
            auto prot = it->second.prot;
            do {
                stop += kPage;
                ++it;
            } while (it != last && it->first == stop && !it->second.source &&
                     (!splitByProtection || it->second.prot == prot));
            apply(start, stop - start, prot);
        }
    }

    bool accessible(uint64_t addr, uint64_t length, unsigned prot, bool releasable = false,
                    bool allowPermanent = false) {
        if (!releasable && memory.onStack(addr, length)) return true;
        if (addr >= guest_hi() || length > guest_hi() - addr) return false;
        for (auto p = round_down(addr); p < addr + length; p += kPage) {
            if (cache && !releasable && !pages.contains(p) && !pageIn(p, prot)) return false;
            auto it = pages.find(p);
            if (it == pages.end() || (it->second.prot & prot) != prot ||
                (releasable && !it->second.releasable && !(allowPermanent && it->second.permanent))) return false;
            if ((prot & 1) && it->second.source) loadMedia(p, it->second);
            if ((prot & 2) && !releasable) chargePrivate(p, it->second);
        }
        return true;
    }

    bool copyIn(uint64_t addr, void* data, size_t length) {
        if (!accessible(addr, length, 1)) return false;
        memory.read(addr, data, length);
        return true;
    }

    bool copyOut(uint64_t addr, const void* data, size_t length) {
        if (!accessible(addr, length, 2)) return false;
        memory.write(addr, data, length);
        return true;
    }

    // launchd's DynamicRegion v3, adapted from iDroid kernel/loader.cpp.
    void loadDynamicRegion(const Mounts& paths) {
        if (!cache || !cache->dynamicSize) return;
        auto [device, inode] = files.remember(paths.cache, paths.cacheName);
        struct Region {
            char magic[16] = "dyld_data    v3";
            uint32_t device, reserved;
            uint64_t inode;
            uint32_t cryptexOffset, pathOffset;
            uint64_t padding, systemFlags[2], processorFlags[2];
        } header{};
        static_assert(sizeof(Region) == 80);
        header.device = device;
        header.inode = inode;
        std::string cryptex;
        for (std::string_view prefix : {"/System/Cryptexes/OS/", "/System/Volumes/Preboot/Cryptexes/OS/"})
            if (paths.cacheName.starts_with(prefix)) cryptex = prefix.substr(0, prefix.size() - 1);
        header.cryptexOffset = sizeof header;
        header.pathOffset = uint32_t(sizeof header + cryptex.size() + 1);
        std::vector<uint8_t> data(header.pathOffset + paths.cacheName.size() + 1);
        if (data.size() > cache->dynamicSize) throw std::runtime_error("dyld dynamic region too small");
        std::memcpy(data.data(), &header, sizeof header);
        std::memcpy(data.data() + header.cryptexOffset, cryptex.c_str(), cryptex.size() + 1);
        std::memcpy(data.data() + header.pathOffset, paths.cacheName.c_str(), paths.cacheName.size() + 1);
        reserve(cache->dynamicAddress, round_up(cache->dynamicSize), 1, data, false);
    }

    Result queryPolicy(const Args& a) {
        using namespace idroid::darwin;
        if (a[1] == 90 && (files.hasRuntime() || files.hasHome())) {
            // amfi_check_dyld_policy_self layout from iDroid bsd.cpp. dyld
            // resolves bundle-relative install names in the guest namespace.
            char policy[sizeof "AMFI"];
            if (!copyIn(a[0], policy, sizeof policy)) return {EFAULT_, true};
            if (std::memcmp(policy, "AMFI", sizeof policy)) return {ENOSYS_, true};
            struct { uint64_t input, output; } request{};
            if (!copyIn(a[2], &request, sizeof request)) return {EFAULT_, true};
            constexpr uint64_t allowAtPaths = 1u << 0, allowPathVars = 1u << 1;
            uint64_t result = 0;
            if (request.input == 0) {
                if (files.hasHome()) result |= allowAtPaths;
                if (files.hasRuntime()) result |= allowPathVars;
            }
            if (ports.trace) std::fprintf(stderr, " dyld_policy=%llx/%llx",
                (unsigned long long)request.input, (unsigned long long)result);
            return copyOut(request.output, &result, sizeof result) ? Result{0} : Result{EFAULT_, true};
        }
        if (a[1] != 0x43 && a[1] != 4 && a[1] != 12 && a[1] != 2) return {ENOSYS_, true};
        char policy[sizeof "Sandbox"];
        if (!copyIn(a[0], policy, sizeof policy)) return {EFAULT_, true};
        if (std::memcmp(policy, "Sandbox", sizeof policy)) return {ENOSYS_, true};
        if (a[1] == 2) {
            // iDroid sandbox_check ABI. CFPreferences keeps its descriptor
            // open only when the current process can use dup. GUARD_DUP
            // is still checked separately on each descriptor.
            struct { uint64_t result, pid, operation, type, argument; } check{};
            if (!copyIn(a[2], &check, sizeof check)) return {EFAULT_, true};
            if (check.type == 6 && files.systemMode()) { // Mach service name filter
                std::string op, service;
                auto result = copyPath(check.operation, op);
                if (result.error) return result;
                if (op != "mach-lookup") return {ENOSYS_, true};
                result = copyPath(check.argument, service, 128);
                if (result.error) return result;
                if (service.empty()) return {EINVAL_, true};
                // Only the verified guest init may query its own workers.
                // This runtime exposes the session bootstrap namespace to
                // firmware platform processes. launchd resolves the name.
                auto pid = uint32_t(check.pid);
                if (!processSigning) return {ENOSYS_, true};
                auto flags = processSigning->flags;
                if (pid != ports.selfPid) {
                    if (!processSigning->verifiedInitParent || !children) return {EPERM_, true};
                    if (!children->live(pid)) return {ESRCH_, true};
                    system_process::QueryIdentity identity;
                    result = children->signing(pid, identity, system_process::SigningQuery::status, true);
                    if (result.error) return result;
                    flags = identity.flags;
                }
                uint64_t denied = !(flags & codesign::bootStatusPlatform);
                return copyOut(check.result, &denied, sizeof denied) ? Result{0} : Result{EFAULT_, true};
            }
            if (check.type != 0x41 && check.type != 1) return {ENOSYS_, true};
            if (uint32_t(check.pid) != ports.selfPid) return {ESRCH_, true};
            std::string op;
            auto result = copyPath(check.operation, op);
            if (result.error) return result;
            uint64_t denied = 0;
            if (check.type == 1 && (op == "file-write-data" || op == "file-read-data")) {
                // Use the same guest mounts and ownership rules as access(2).
                auto access = accessFile(check.argument, op == "file-write-data" ? 2 : 4);
                if (access.error && access.value == EFAULT_) return access;
                denied = access.error;
            } else if (check.type != 0x41 || op != "syscall-unix" || check.argument != idroid::gen::B_dup)
                return {ENOSYS_, true};
            return copyOut(check.result, &denied, sizeof denied) ? Result{0} : Result{EFAULT_, true};
        }
        if (a[1] == 12) {
            // sandbox_passthrough_access(fd, rights). CFPreferences opens
            // its target read-only and checks the underlying file before
            // replacing it. This query never changes the open file's mode.
            uint64_t args[2];
            if (!copyIn(a[2], args, sizeof args)) return {EFAULT_, true};
            constexpr uint64_t writeData = 2, writeAttributes = 0x100;
            if (!args[1] || (args[1] & ~(writeData | writeAttributes))) return {ENOTSUP_, true};
            stat64_ info{};
            auto result = files.stat(args[0], info);
            if (result.error) return result;
            if (files.readOnlyMount(args[0])) return {EROFS_, true};
            if (files.device(args[0]) || !(info.mode & 0200)) return {EACCES_, true};
            return {0};
        }
        if (a[1] == 0x43) {
            uint64_t destinations[2];
            if (!copyIn(a[2], destinations, sizeof destinations)) return {EFAULT_, true};
            for (auto ptr : destinations)
                if (ptr && !accessible(ptr, sizeof(uint64_t), 2)) return {EFAULT_, true};
            // No Apple sandbox profile or MobileContainerManager request is
            // installed by exec. HOME is provisioned by the Windows host
            // before launch, independently of these two policy flags.
            uint64_t expected[2]{};
            for (unsigned i = 0; i < 2; ++i)
                if (destinations[i]) memory.write(destinations[i], expected + i, sizeof(uint64_t));
            return {0};
        }
        uint64_t args[4];
        if (!copyIn(a[2], args, sizeof args)) return {EFAULT_, true};
        if (uint32_t(args[0]) != ports.selfPid) return {ESRCH_, true};
        if (!files.hasHome()) return {ENOTSUP_, true};
        auto path = std::string(Mounts::data.substr(0, Mounts::data.size() - 1));
        if (args[3] <= path.size()) return {ENOMEM_, true};
        return copyOut(args[2], path.c_str(), path.size() + 1) ? Result{0} : Result{EFAULT_, true};
    }

    Result copyPath(uint64_t addr, std::string& path, size_t limit = idroid::path::kMax, bool log = true) {
        using namespace idroid::darwin;
        // Stop at each page boundary so a terminator in the final readable
        // byte never requires access to the following page.
        char chunk[256];
        while (path.size() < limit) {
            auto count = std::min<size_t>({sizeof chunk, kPage - addr % kPage, limit - path.size()});
            if (!copyIn(addr, chunk, count)) return {EFAULT_, true};
            auto end = std::find(chunk, chunk + count, '\0');
            path.append(chunk, end);
            if (end != chunk + count) {
                if (log && ports.trace) {
                    auto label = path;
                    for (auto& c : label) if (static_cast<unsigned char>(c) < 32 || c == 127) c = '?';
                    std::fprintf(stderr, " path=%s", label.c_str());
                }
                return {0};
            }
            addr += count;
        }
        return {ENAMETOOLONG_, true};
    }

    Result spawnStrings(uint64_t vector, std::vector<std::string>& strings, size_t& remaining) {
        using namespace idroid::darwin;
        if (!vector) return {0};
        for (size_t i = 0; i <= system_process::maxStrings; ++i) {
            uint64_t pointer = 0;
            if (!copyIn(vector + i * sizeof pointer, &pointer, sizeof pointer)) return {EFAULT_, true};
            if (!pointer) return {0};
            if (!remaining || i == system_process::maxStrings) break;
            std::string text;
            auto read = copyPath(pointer, text, remaining, false);
            if (read.error) return read.value == ENAMETOOLONG_ ? Result{7, true} : read;
            remaining -= text.size() + 1;
            strings.push_back(std::move(text));
        }
        return {7, true}; // Darwin E2BIG.
    }

    bool canSetSystemSpawnPolicy() const {
        return credentials && ports.selfPid == 1 && !ports.kernel.uid && processSigning &&
               processSigning->verifiedInitParent && processTrust;
    }

    Result spawnCredentials(spawn_abi::Block block, std::span<uint8_t> attrs, bool newSession,
                            system_process::Startup& state) {
        using namespace idroid::darwin;
        namespace abi = spawn_abi;
        constexpr auto offsetFromEnd = (abi::Descriptor::extensionCount - abi::Descriptor::credentialsIndex) * sizeof(uint64_t);
        auto pointer = attrs.subspan(attrs.size() - offsetFromEnd, sizeof(uint64_t));
        if (field<uint64_t>(pointer.data()) != block.pointer) return {EINVAL_, true};
        if (!canSetSystemSpawnPolicy()) return {EPERM_, true};
        abi::PosixCredentials request{};
        if (block.size != sizeof request) return {ERANGE_, true};
        if (!copyIn(block.pointer, &request, sizeof request)) return {EFAULT_, true};
        if (ports.trace) std::fprintf(stderr, " spawn-credentials=%x/%u/%u/%u/%u",
            request.flags, request.uid, request.gid, request.groupCount, request.membershipUid);

        constexpr uint32_t userGroup = abi::credentialUid | abi::credentialGid;
        constexpr uint32_t supported = userGroup | abi::credentialGroups | abi::credentialLogin;
        if ((request.flags & ~supported) || (request.flags & userGroup) != userGroup)
            return {ENOTSUP_, true};
        if (!request.uid || !request.gid) return {EPERM_, true};
        Mounts::Credentials child{request.uid, request.gid, 1, {request.gid}};
        if (request.flags & abi::credentialGroups) {
            if (request.membershipUid != abi::noMembershipUid) return {ENOTSUP_, true};
            child.groupCount = request.groupCount;
            child.groups = request.groups;
        }
        if (!child.valid()) return {EINVAL_, true};
        if (request.flags & abi::credentialLogin) {
            if (!newSession) return {ENOTSUP_, true};
            auto end = std::ranges::find(request.login, char{});
            if (end == request.login.end()) return {EINVAL_, true};
            state.login.fill(0);
            std::copy(request.login.begin(), end, state.login.begin());
        }
        state.credentials = child;
        state.posixCredentials = 1;
        std::ranges::fill(pointer, 0);
        return {0};
    }

    Result spawnAttributes(spawn_abi::Block block, spawn_abi::Block actions, spawn_abi::Block groups,
                           spawn_abi::Block posixCred, spawn_abi::Block conclave,
                           system_process::Startup& state,
                           bool& closeUnlisted, bool& suspended, spawn_abi::Policy& policy) {
        using namespace idroid::darwin;
        namespace abi = spawn_abi;
        if (!block.size) return {0};
        if (!abi::supportedAttributeLayout(block.size)) {
            if (ports.trace) std::fprintf(stderr, " unsupported-spawn-policy=layout");
            return {ENOTSUP_, true};
        }
        std::array<uint8_t, abi::ios27AttributeBytes> bytes{};
        auto input = std::span(bytes).first(size_t(block.size));
        if (!copyIn(block.pointer, input.data(), input.size())) return {EFAULT_, true};
        if (actions.size) {
            const size_t offset = input.size() - 7 * sizeof(uint64_t);
            if (field<uint64_t>(input.data() + offset) != actions.pointer) return {EINVAL_, true};
            std::ranges::fill(input.subspan(offset, sizeof(uint64_t)), 0);
        }
        if (groups.size) {
            const size_t offset = input.size() - 5 * sizeof(uint64_t);
            std::array<abi::Coalition, 2> entries{};
            if (groups.size != sizeof entries || field<uint64_t>(input.data() + offset) != groups.pointer)
                return {EINVAL_, true};
            if (application || ports.selfPid != 1 || ports.kernel.uid) return {EPERM_, true};
            if (!copyIn(groups.pointer, &entries, sizeof entries)) return {EFAULT_, true};
            for (size_t type = 0; type < entries.size(); ++type) {
                auto& entry = entries[type];
                if (ports.trace) std::fprintf(stderr, " coalition[%zu]=%llu/%u", type,
                                              (unsigned long long)entry.id, entry.role);
                if (entry.reserved || entry.padding || entry.role > 3 || (!entry.id && entry.role))
                    return {EINVAL_, true};
                if (!entry.id) continue;
                auto it = coalitions.find(entry.id);
                if (it == coalitions.end() || it->second.terminated) return {ESRCH_, true};
                if (((it->second.flags >> 4) & 15) != type) return {EINVAL_, true};
                state.membership.ids[type] = entry.id;
                state.membership.roles[type] = entry.role;
            }
            std::ranges::fill(input.subspan(offset, sizeof(uint64_t)), 0);
        }
        abi::Attributes attr;
        std::memcpy(&attr, input.data(), sizeof attr);
        policy = abi::readPolicy(input);
        policy.replace = (attr.flags & abi::setExec) != 0;
        if (ports.trace) std::fprintf(stderr, " spawn-flags=%x spawn-type=%x spawn-crash=%x spawn-launch=%u spawn-security=%x",
            unsigned(attr.flags), policy.processType, policy.crashBehavior, unsigned(policy.launchType), policy.taskSecurity);
        constexpr uint16_t supported = abi::resetIds | abi::setGroup | abi::setSignalDefault |
            abi::setSignalMask | abi::setExec | abi::startSuspended | abi::nanoAllocator | abi::setSession | abi::closeUnlisted;
        state.nanoAllocator = (attr.flags & abi::nanoAllocator) != 0;
        const char* unsupported = nullptr;
        if (policy.launchType && !policy.systemService()) unsupported = "launch-type";
        else if (policy.taskSecurity) unsupported = "task-security";
        else if (policy.systemService()) {
            if (policy.replace) {
                if (!processSigning || !processSigning->serviceProxy || ports.kernel.parentPid != 1)
                    unsupported = "service-proxy";
            } else if (!processSigning || !processSigning->verifiedInitParent || application)
                unsupported = "launch-type-caller";
            else if (!processSigning->systemServiceLauncher)
                unsupported = "launch-type-firmware";
        }
        if (!unsupported && policy.crashBehavior &&
            (!processSigning || !processSigning->panicCrashEntitled)) unsupported = "crash-entitlement";
        if (!unsupported && policy.replace) {
            const auto allowed = abi::setExec | abi::closeUnlisted |
                (policy.systemService() ? abi::setSignalMask | abi::setSignalDefault : 0);
            if (!replaceImage || !credentials || application || (attr.flags & ~allowed) ||
                policy.processType || policy.crashBehavior || groups.size || posixCred.size ||
                (!policy.systemService() && actions.size)) unsupported = "setexec-options";
        }
        if (!unsupported && !policy.systemService()) unsupported = policy.unsupportedBehavior();
        if (!unsupported && (attr.flags & ~supported)) unsupported = "flags";
        auto portLimit = input.subspan(abi::portSpaceHardLimitOffset, sizeof(uint32_t));
        if (!unsupported && !policy.replace) {
            state.portHardLimit = field<uint32_t>(portLimit.data());
            if (state.portHardLimit) {
                if (!canSetSystemSpawnPolicy()) return {EPERM_, true};
                std::ranges::fill(portLimit, 0);
                if (ports.trace) std::fprintf(stderr, " port-hard-limit=%u", state.portHardLimit);
            }
        }
        if (!unsupported && policy.processType == abi::appDefault) {
            if (!canSetSystemSpawnPolicy()) return {EPERM_, true};
            auto role = input.subspan(0x58, sizeof(uint32_t));
            auto requested = field<uint32_t>(role.data());
            if (requested && requested != abi::uiFocal) return {ENOTSUP_, true};
            // The default iOS role for APP_DEFAULT is foreground too.
            state.foregroundApplication = 1;
            std::ranges::fill(role, 0);
        }
        if (!unsupported && policy.systemService()) {
            auto& limits = state.membership;
            auto take = [&](size_t offset) {
                auto value = field<uint32_t>(input.data() + offset);
                std::ranges::fill(input.subspan(offset, 4), 0);
                return value;
            };
            auto flags = field<uint16_t>(input.data() + 0x40);
            constexpr uint16_t inactiveFatal = 8;
            if (flags == abi::jetsamSet || flags == (abi::jetsamSet | abi::useEffectivePriority) ||
                (policy.replace && flags == (abi::jetsamSet | inactiveFatal))) {
                std::ranges::fill(input.subspan(0x40, 2), 0);
                limits.jetsamPriority = int32_t(take(0x44));
                auto active = int32_t(take(0x48)), inactive = int32_t(take(0x4c));
                // Equal foreground and background limits need no state transition.
                if (active != inactive || active < -1) return {ENOTSUP_, true};
                if (active > 0) limits.memoryLimitMB = uint32_t(active);
                if (ports.trace) std::fprintf(stderr, " jetsam-priority=%d limit-mb=%d",
                                              limits.jetsamPriority, active);
            }
            if (policy.replace && field<uint64_t>(input.data() + 0x28) == 0xfe &&
                !field<uint64_t>(input.data() + 0x30)) {
                // No CPU monitor interval. Retain the worker's execution budget.
                take(0x28);
            }
            if (policy.processType == abi::appDefault || policy.replace) {
                limits.role = take(0x58);
                limits.threadLimit = take(0x5c);
                if (limits.role > 1)
                    return {ENOTSUP_, true};
            }
            if (input.size() == abi::ios27AttributeBytes) {
                limits.portSoftLimit = take(0x84);
                limits.portHardLimit = policy.replace ? take(0x88) : state.portHardLimit;
                if (limits.portHardLimit && limits.portSoftLimit > limits.portHardLimit)
                    return {EINVAL_, true};
                limits.crashCount = take(0xb4);
                limits.throttleSeconds = take(0xb8);
            }
            // XNU only binds the identifier when ExclaveCore is present.
            // This machine has no exclave hardware. Validate the ABI regardless.
            if (conclave.size) {
                std::array<char, 128> id{};
                auto offset = input.size() - sizeof(uint64_t);
                if (conclave.size != id.size() || field<uint64_t>(input.data() + offset) != conclave.pointer)
                    return {EINVAL_, true};
                if (!copyIn(conclave.pointer, id.data(), id.size())) return {EFAULT_, true};
                if (std::ranges::find(id, '\0') == id.end()) return {ENAMETOOLONG_, true};
                std::ranges::fill(input.subspan(offset), 0);
            }
        } else if (conclave.size) {
            return {ENOTSUP_, true};
        }
        // This model uses matching real/effective IDs. XNU additionally
        // resets the advisory group list before adopting explicit credentials.
        if (attr.flags & abi::resetIds) {
            state.credentials.groupCount = 1;
            state.credentials.groups = {state.credentials.gid};
        }
        if (!unsupported && posixCred.size) {
            auto result = spawnCredentials(posixCred, input, (attr.flags & abi::setSession) != 0, state);
            if (result.error) return result;
        }
        if (!unsupported && !abi::defaultExtensions(input, policy)) {
            unsupported = "additional-attributes";
            if (ports.trace)
                for (size_t i = sizeof(abi::Attributes); i < input.size(); ++i)
                    if (input[i]) std::fprintf(stderr, " attr[%zx]=%x", i, unsigned(input[i]));
        }
        if (unsupported) {
            if (ports.trace) std::fprintf(stderr, " unsupported-spawn-policy=%s", unsupported);
            return {ENOTSUP_, true};
        }
        if ((attr.flags & abi::setGroup) && attr.group < 0) return {EINVAL_, true};
        if (attr.flags & abi::setGroup) {
            if (!attr.group) state.group = system_process::childIdentity;
            else if (uint32_t(attr.group) == groupId || children->liveGroup(attr.group, sessionId))
                state.group = uint32_t(attr.group);
            else return {EPERM_, true};
        }
        if (attr.flags & abi::setSession) {
            if (state.group == system_process::childIdentity) return {EPERM_, true};
            state.group = state.session = system_process::childIdentity;
        }
        if (attr.flags & abi::setSignalMask)
            state.signalMask = attr.signalMask & ~((1u << 8) | (1u << 16));
        // The guest has no inherited signal dispositions.
        suspended = (attr.flags & abi::startSuspended) != 0;
        closeUnlisted = (attr.flags & abi::closeUnlisted) != 0;
        return {0};
    }

    Result readSpawnPorts(spawn_abi::Block actions, std::vector<spawn_abi::PortAction>& requests) {
        using namespace idroid::darwin;
        spawn_abi::ActionHeader header{};
        if (actions.size < sizeof header) return {EINVAL_, true};
        if (!copyIn(actions.pointer, &header, sizeof header)) return {EFAULT_, true};
        if (header.count <= 0 || header.capacity < header.count ||
            actions.size != sizeof header + uint64_t(header.count) * sizeof(spawn_abi::PortAction))
            return {EINVAL_, true};
        if (header.count > 128) return {ENOTSUP_, true};
        requests.resize(header.count);
        if (!copyIn(actions.pointer + sizeof header, requests.data(), actions.size - sizeof header))
            return {EFAULT_, true};
        if (ports.trace) for (const auto& r : requests)
            std::fprintf(stderr, " spawn-port=%u/%x/%x/%x/%x/%u", r.type, r.mask, r.name, r.behavior,
                         r.flavor, r.which);
        return {0};
    }

    Result spawnFiles(spawn_abi::Block block, bool closeUnlisted, std::vector<BootDescriptor>& output,
                      Files::Transfer transfer) {
        using namespace idroid::darwin;
        namespace abi = spawn_abi;
        if (!files.spawnAtDefaultDirectory()) return {ENOTSUP_, true};
        auto table = files.spawnFiles(transfer);
        if (block.size) {
            abi::ActionHeader header{};
            if (block.size < sizeof header) return {EINVAL_, true};
            if (!copyIn(block.pointer, &header, sizeof header)) return {EFAULT_, true};
            if (header.count <= 0 || header.capacity < header.count ||
                block.size != sizeof header + uint64_t(header.count) * sizeof(abi::FileAction))
                return {EINVAL_, true};
            if (header.count > 128) return {ENOTSUP_, true};
            for (size_t i = 0; i < size_t(header.count); ++i) {
                abi::FileAction action{};
                const auto pointer = block.pointer + sizeof header + i * sizeof action;
                if (!copyIn(pointer, &action, sizeof action)) return {EFAULT_, true};
                if (ports.trace) std::fprintf(stderr, " spawn-action=%d/%d", action.kind, action.fd);
                if (auto result = applySpawnFileAction(table, action); result.error) return result;
            }
        }
        for (auto& [fd, file] : table) {
            if ((file.flags & O_CLOEXEC_) || (closeUnlisted && !file.explicitInherit)) continue;
            if (!file.synthetic || file.guarded || output.size() == maxBootDescriptors) return {ENOTSUP_, true};
            output.push_back({fd, file.flags & BootDescriptor::allowedFlags, file.console});
        }
        return {0};
    }

    static Result applySpawnFileAction(std::map<uint32_t, Files::SpawnFile>& table,
                                       const spawn_abi::FileAction& action) {
        using namespace idroid::darwin;
        namespace abi = spawn_abi;
        const auto fd = uint32_t(action.fd);
        if (fd >= Files::spawnDescriptorLimit()) return {EBADF_, true};
        auto currentFile = table.find(fd);
        if (action.kind == abi::openFile) {
            auto& open = action.argument.open;
            auto end = std::find(std::begin(open.path), std::end(open.path), '\0');
            if (end == std::end(open.path)) return {ENAMETOOLONG_, true};
            std::string_view path(open.path, size_t(end - open.path));
            if (path != "/dev/null" && path != "/dev/console") return {ENOTSUP_, true};
            if (open.flags & ~(O_ACCMODE_ | O_NONBLOCK_ | O_NOCTTY_) || (open.flags & O_ACCMODE_) == O_ACCMODE_)
                return {ENOTSUP_, true};
            if (currentFile != table.end() && currentFile->second.guarded) return {EPERM_, true};
            table.insert_or_assign(fd, Files::SpawnFile{open.flags, uint8_t(path == "/dev/console" ? 2 : 0),
                                                       true, false, true});
            return {0};
        }
        if (action.kind != abi::closeFile && action.kind != abi::duplicateFile && action.kind != abi::inheritFile)
            return {ENOTSUP_, true};
        if (currentFile == table.end()) return {EBADF_, true};
        if (currentFile->second.guarded) return {EPERM_, true};
        if (action.kind == abi::closeFile) {
            table.erase(currentFile);
        } else if (action.kind == abi::inheritFile) {
            currentFile->second.flags &= ~O_CLOEXEC_;
            currentFile->second.explicitInherit = true;
        } else {
            const auto to = uint32_t(action.argument.destination);
            if (to >= Files::spawnDescriptorLimit()) return {EBADF_, true};
            auto existing = table.find(to);
            if (existing != table.end() && existing->second.guarded) return {EPERM_, true};
            auto duplicate = currentFile->second;
            if (fd != to) duplicate.flags &= ~O_CLOEXEC_;
            duplicate.explicitInherit = true;
            table.insert_or_assign(to, duplicate);
        }
        return {0};
    }

    Result spawn(const Args& a) {
        using namespace idroid::darwin;
        if (!children) return {ENOSYS_, true};
        std::string path;
        if (auto result = copyPath(a[1], path); result.error) return result;
        system_process::Startup state{};
        state.parent = ports.selfPid;
        state.parentUniqueId = uniqueInfo.unique;
        state.parentVersion = uint32_t(uniqueInfo.version);
        if (!application) state.display = ports.kernel.display;
        state.login = login;
        state.membership.ids = membership.ids;
        if (credentials) state.credentials = *credentials;
        state.group = groupId;
        state.session = sessionId;
        state.timeout = childTimeout;
        state.instructions = childInstructions;
        state.signalMask = threads[current].signalMask;
        spawn_abi::Descriptor desc{};
        bool closeUnlisted = false, suspended = false;
        spawn_abi::Policy policy;
        std::vector<uint32_t> watchPorts;
        std::optional<uint32_t> special;
        std::shared_ptr<SharedEntry> registered;
        if (a[2]) {
            if (!copyIn(a[2], &desc, sizeof desc)) return {EFAULT_, true};
            if (ports.trace) std::fprintf(stderr, " spawn-attr=%llu spawn-files=%llu",
                                          (unsigned long long)desc.attributes.size, (unsigned long long)desc.actions.size);
            if (!desc.attributes.valid() || !desc.actions.valid()) return {EINVAL_, true};
            auto actions = desc.extensions[0];
            if (!actions.valid() || (actions.size && !desc.attributes.size)) return {EINVAL_, true};
            auto groups = desc.extensions[2];
            auto posixCred = desc.extensions[spawn_abi::Descriptor::credentialsIndex];
            if (!groups.valid() || !posixCred.valid() ||
                ((groups.size || posixCred.size) && !desc.attributes.size)) return {EINVAL_, true};
            if (ports.trace) std::fprintf(stderr, " spawn-ports=%llu spawn-groups=%llu",
                (unsigned long long)actions.size, (unsigned long long)groups.size);
            if (ports.trace) for (size_t i = 1; i < desc.extensions.size(); ++i)
                if (i != 2 && desc.extensions[i].size)
                    std::fprintf(stderr, " spawn-extension[%zu]=%llu", i, (unsigned long long)desc.extensions[i].size);
            auto conclave = desc.extensions[6];
            if (!conclave.valid() || (conclave.size && !desc.attributes.size)) return {EINVAL_, true};
            if (auto result = spawnAttributes(desc.attributes, actions, groups, posixCred, conclave, state,
                                              closeUnlisted, suspended, policy); result.error) {
                if (ports.trace && policy.replace && actions.size) {
                    std::vector<spawn_abi::PortAction> requests;
                    readSpawnPorts(actions, requests);
                }
                return result;
            }
            if (actions.size) {
                if (application) return {ENOTSUP_, true};
                std::vector<spawn_abi::PortAction> requests;
                if (auto result = readSpawnPorts(actions, requests); result.error) return result;
                for (auto& action : requests) {
                    if (action.mask || action.behavior || action.flavor)
                        return {ENOTSUP_, true};
                    if (action.type == 0 && action.which == 4 && !special) {
                        if (action.name && !ports.hasBootstrapSend(action.name)) return {EINVAL_, true};
                        special = action.name;
                        continue;
                    }
                    if (action.which) return {ENOTSUP_, true};
                    if (action.type == 3) { // PSPA_IMP_WATCHPORTS, COPY_SEND
                        if (!ports.canWatch(action.name) ||
                            std::ranges::find(watchPorts, action.name) != watchPorts.end())
                            return {EINVAL_, true};
                        watchPorts.push_back(action.name);
                    } else if (action.type == 4 && !registered) { // PSPA_REGISTERED_PORTS, first slot only
                        registered = ports.registeredEntry(action.name);
                        if (!registered) return {ENOTSUP_, true};
                        if (ports.trace) std::fprintf(stderr, " spawn-registered-memory=%x", action.name);
                    } else return {ENOTSUP_, true};
                }
            }
            for (size_t i = 1; i < desc.extensions.size(); ++i) {
                if (i == 2 || i == 6 || i == spawn_abi::Descriptor::credentialsIndex) continue;
                auto extension = desc.extensions[i];
                if (!extension.valid()) return {EINVAL_, true};
                if (extension.size) {
                    if (ports.trace) std::fprintf(stderr, " unsupported-spawn-extension=%zu/%llu",
                                                  i, (unsigned long long)extension.size);
                    return {ENOTSUP_, true};
                }
            }
        }
        if (!policy.replace && a[0] && !accessible(a[0], sizeof(uint32_t), 2)) return {EFAULT_, true};
        std::vector<BootDescriptor> descriptors;
        if (auto result = spawnFiles(desc.actions, closeUnlisted, descriptors,
                                     policy.replace ? Files::Transfer::exec : Files::Transfer::spawn); result.error)
            return result;
        std::vector<std::string> args, env;
        size_t remaining = system_process::maxText - path.size() - 1;
        if (auto result = spawnStrings(a[3], args, remaining); result.error) return result;
        if (auto result = spawnStrings(a[4], env, remaining); result.error) return result;
        if (policy.replace && args.empty()) return {EINVAL_, true};
        if (policy.replace && !policy.systemService()) {
            return replaceProcessImage({std::move(path), std::move(args), std::move(env),
                std::move(descriptors), state.signalMask, groupId, sessionId, login});
        }
        if (application) {
            for (std::string_view entry : env) {
                auto name = entry.substr(0, entry.find('='));
                if (name.starts_with("DYLD_") || name.starts_with("LD_") || name.starts_with("IUWP_") ||
                    name.starts_with("__XPC") || name == "HOME" || name == "TMPDIR" || name == "CFFIXED_USER_HOME")
                    return {EACCES_, true};
            }
        }
        // A port action supplying registered memory replaces that slot only.
        auto bootstrap = special.value_or(ports.kernel.bootstrapPort);
        if (policy.replace) {
            if (registered || !watchPorts.empty() || ports.kernel.registered[1] || ports.kernel.registered[2] ||
                desc.extensions[2].size || desc.extensions[4].size) return {ENOTSUP_, true};
            Mounts::Exec next{};
            next.bootstrap = ports.inheritedSend(bootstrap);
            next.registered = ports.inheritedSend(ports.kernel.registered[0]);
            if ((bootstrap && !next.bootstrap) || (ports.kernel.registered[0] && !next.registered))
                return {ENOTSUP_, true};
            next.systemService = policy.systemService();
            next.path = std::move(path);
            next.args = std::move(args);
            next.env = std::move(env);
            next.files = std::move(descriptors);
            next.signalMask = state.signalMask;
            next.group = groupId;
            next.session = sessionId;
            next.login = login;
            next.credentials = *credentials;
            next.membership = state.membership;
            next.membership.roles = membership.roles;
            auto result = replaceImage(std::move(next));
            if (!result.error) exited = true;
            return result;
        }
        if (!application && !registered) {
            if (ports.kernel.registered[1] || ports.kernel.registered[2]) return {ENOTSUP_, true};
            state.registeredBootstrap = ports.kernel.registered[0] != 0;
        }
        auto child = children->create(processRoot, systemData, path, state, args, env, descriptors,
                                      [&](BootAudit audit) {
                                          return ports.copyChildBootstrap(state.registeredBootstrap, bootstrap, special.has_value(), audit);
                                      },
                                      processTrust, application,
                                      suspended, !application && (state.registeredBootstrap || bootstrap),
                                      policy, ports.trace, registered);
        if (child.error) return child;
        const auto pid = uint32_t(child.value);
        for (auto name : watchPorts) ports.watch(name, pid);
        if (a[0]) memory.write(a[0], &pid, sizeof pid);
        return {0};
    }

    Result execve(const Args& a) {
        using namespace idroid::darwin;
        if (!replaceImage || !credentials) return {ENOTSUP_, true};
        Mounts::Exec next{};
        if (auto read = copyPath(a[0], next.path); read.error) return read;
        size_t remaining = system_process::maxText - next.path.size() - 1;
        if (auto read = spawnStrings(a[1], next.args, remaining); read.error) return read;
        if (next.args.empty()) return {EINVAL_, true};
        if (auto read = spawnStrings(a[2], next.env, remaining); read.error) return read;
        if (auto result = spawnFiles({}, false, next.files, Files::Transfer::exec); result.error) return result;
        next.signalMask = threads[current].signalMask;
        next.group = groupId;
        next.session = sessionId;
        next.login = login;
        return replaceProcessImage(std::move(next));
    }

    Result replaceProcessImage(Mounts::Exec next) {
        auto surviving = ports.execPorts();
        if (!surviving) return {idroid::darwin::ENOTSUP_, true};
        next.keepBootstrap = surviving->bootstrap;
        next.registeredBootstrap = surviving->registeredBootstrap;
        next.keepRegisteredMemory = surviving->registeredMemory;
        next.credentials = *credentials;
        next.membership = membership;
        auto result = replaceImage(std::move(next));
        if (!result.error) exited = true;
        return result;
    }

    bool hasChild(uint32_t pid) { return children && children->has(pid); }
    std::optional<int> childStatus(uint32_t pid) {
        auto status = children ? children->status(pid) : std::nullopt;
        if (status) ports.unwatch(pid);
        return status;
    }
    Result signalChild(const Args& a, bool resume) {
        using namespace idroid::darwin;
        if (!children) return {ENOSYS_, true};
        return children->signal(uint32_t(a[0]), resume ? 19 : int32_t(a[1]));
    }

    Result procDirtyControl(uint32_t pid, uint32_t operation, uint32_t control) {
        using namespace idroid::darwin;
        using namespace proc_dirty;
        // XNU bsd/sys/proc_info.h. Other commands have idle-exit or
        // shutdown effects and require the corresponding Jetsam policy.
        constexpr uint32_t track = 1, set = 2, get = 3;
        if (!credentials) return {ENOTSUP_, true};
        if (pid != ports.selfPid) {
            if (!children || !children->has(pid)) return {ESRCH_, true};
            return operation == get ? children->dirtyStatus(pid) : Result{ENOTSUP_, true};
        }
        if (operation == get)
            return {dirtyStatus ? std::atomic_ref(*dirtyStatus).load() : 0u};
        if (!dirtyStatus) return {EPERM_, true};
        auto flags = std::atomic_ref(*dirtyStatus);
        if (operation == track) {
            if (control & ~tracked) return {ENOTSUP_, true};
            flags.fetch_or(control);
            return {0};
        }
        if (operation != set) return {ENOTSUP_, true};
        const auto prior = flags.load();
        if (!(prior & tracked)) return {EINVAL_, true};
        if (bool(prior & dirty) == bool(control)) return {EALREADY_, true};
        flags.store(control ? prior | dirty : prior & ~dirty);
        return {0};
    }

    Result memoryStatusControl(const Args& a) {
        using namespace idroid::darwin;
        constexpr uint32_t getPriorityList = 1;
        constexpr auto entrySize = sizeof(MemoryStatusPriority);
        if (uint32_t(a[0]) != getPriorityList) return {ENOSYS_, true};
        if (!credentials || ports.kernel.uid) return {EPERM_, true};
        const uint32_t pid = uint32_t(a[1]);
        if (!pid) return {ENOTSUP_, true}; // Requires a session-wide process table.
        if (a[4] > 65536) return {EINVAL_, true};
        if (!a[3]) return {entrySize};
        if (a[4] != entrySize) return {EINVAL_, true};

        std::optional<MemoryStatusPriority> info;
        if (pid == ports.selfPid) {
            const int32_t priority = pid == 1 ? MemoryStatusPriority::internalPriority :
                membership.jetsamPriority < 0 ? MemoryStatusPriority::defaultPriority : membership.jetsamPriority;
            info.emplace(MemoryStatusPriority{pid, priority});
            info->observe(dirtyStatus ? std::atomic_ref(*dirtyStatus).load() : 0u, false);
        } else if (children) {
            info = children->memoryStatusPriority(pid);
        }
        if (!info) return {ESRCH_, true};
        if (!copyOut(a[3], &*info, entrySize)) return {EFAULT_, true};
        if (ports.trace) std::fprintf(stderr, " memstat-priority=%d memstat-state=%x", info->priority, info->state);
        return {entrySize};
    }

    Result procBsdInfo(uint32_t flavor, uint64_t out, uint32_t capacity) {
        using namespace idroid::darwin;
        constexpr uint32_t shortFlavor = 13, withUnique = 18;
        constexpr uint32_t running = 2, lp64 = 0x10, sessionLeader = 0x20;
        const auto store = [&](const auto& info) -> Result {
            if (capacity < sizeof info) return {ENOMEM_, true};
            return copyOut(out, &info, sizeof info) ? Result{sizeof info} : Result{EFAULT_, true};
        };
        const auto& state = ports.kernel;
        const uint32_t flags = lp64 | (sessionId == ports.selfPid ? sessionLeader : 0);
        const ProcCredentials uids{state.uid, state.gid, state.uid, state.gid, state.uid, state.gid};
        auto name = std::string_view(executablePath);
        if (auto slash = name.find_last_of("/\\"); slash != name.npos) name.remove_prefix(slash + 1);
        const auto copyName = [&](auto& field) {
            std::copy_n(name.begin(), std::min(name.size(), field.size() - 1), field.begin());
        };
        if (flavor == shortFlavor) {
            ProcShortInfo info{ports.selfPid, state.parentPid, groupId, running, {}, flags, uids};
            copyName(info.command);
            return store(info);
        }
        if (capacity < (flavor == withUnique ? sizeof(ProcBsdWithUniqueInfo) : sizeof(ProcBsdInfo)))
            return {ENOMEM_, true};
        FILETIME created, exited, kernelTime, userTime;
        if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernelTime, &userTime)) return {EIO_, true};
        constexpr uint64_t windowsEpochMicros = 11'644'473'600'000'000ull;
        const auto micros = ((uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime) / 10;
        if (micros < windowsEpochMicros) return {EIO_, true};
        const auto unixMicros = micros - windowsEpochMicros;
        ProcBsdInfo info{};
        info.flags = flags;
        info.status = running;
        info.pid = ports.selfPid;
        info.parentPid = state.parentPid;
        info.credentials = uids;
        copyName(info.command);
        copyName(info.name);
        info.fileCapacity = Files::descriptorLimit;
        info.group = groupId;
        info.ttyDevice = UINT32_MAX; // NODEV, since the guest has no controlling terminal.
        info.startSeconds = unixMicros / 1'000'000;
        info.startMicros = unixMicros % 1'000'000;
        if (flavor == withUnique) return store(ProcBsdWithUniqueInfo{info, uniqueInfo});
        return store(info);
    }

    Result procExitReason(uint32_t pid, uint64_t address, uint32_t size, bool basic) {
        using namespace idroid::darwin;
        using namespace system_process;
        const uint32_t length = basic ? sizeof(ExitReasonInfo) : sizeof(ExitReasonQuery);
        if (size < length) return {ENOMEM_, true};
        if (pid == ports.selfPid) return {EACCES_, true};
        if (!children || !children->has(pid)) return {ESRCH_, true};
        ExitReasonQuery query{};
        if (!basic && !copyIn(address, &query, sizeof query)) return {EFAULT_, true};
        const auto capacity = query.info.dataSize;
        Bytes data;
        if (auto result = children->exitReason(pid, query.info, data); result.error) return result;
        if (!basic) {
            if (!query.dataAddress || capacity < data.size()) return {ENOMEM_, true};
            if (!data.empty() && !copyOut(query.dataAddress, data.data(), data.size())) return {EFAULT_, true};
        }
        return copyOut(address, &query, length) ? Result{length} : Result{EFAULT_, true};
    }

    std::optional<Result> waitChild(const Args& a) {
        using namespace idroid::darwin;
        if (a[2] & ~1ull || a[3]) return Result{ENOTSUP_, true};
        if (!children) return Result{ECHILD_, true};
        return children->wait(int32_t(a[0]), groupId, bool(a[2]), [&](uint32_t pid, int status) {
            if (a[1] && !copyOut(a[1], &status, sizeof status)) return false;
            work.childExited(pid, status);
            ports.unwatch(pid);
            return true;
        });
    }

    Result openFile(uint64_t addr, uint32_t flags, bool metadata = false,
                    int32_t dir = idroid::darwin::AT_FDCWD_) {
        std::string path;
        auto read = copyPath(addr, path);
        if (read.error) return read;
        auto result = files.open(path, flags, metadata, dir);
        if (!result.error && (flags & idroid::darwin::O_TRUNC_))
            vnodes.fileChanged(files, result.value, VnodeWatch::attributed);
        return result;
    }

    Result changePath(Files::Change operation, uint64_t addr, int32_t dir = idroid::darwin::AT_FDCWD_) {
        std::string path;
        auto read = copyPath(addr, path);
        return read.error ? read : files.change(operation, path, dir);
    }

    Result renamePath(int32_t src, uint64_t from, int32_t dst, uint64_t to, uint32_t flags = 0) {
        std::string oldPath, newPath;
        auto first = copyPath(from, oldPath);
        if (first.error) return first;
        auto second = copyPath(to, newPath);
        return second.error ? second : files.rename(oldPath, src, newPath, dst, flags);
    }

    Result statFile(uint64_t source, uint64_t buffer, bool byPath, int32_t dir = idroid::darwin::AT_FDCWD_) {
        auto file = byPath ? openFile(source, 0, true, dir) : Result{source};
        if (file.error) return file;
        idroid::darwin::stat64_ data{};
        auto result = files.stat(file.value, data);
        if (!result.error && !files.readOnlyMount(file.value) && !files.device(file.value)) {
            data.uid = ports.kernel.uid;
            data.gid = ports.kernel.gid;
        }
        if (byPath) files.close(file.value);
        if (result.error) return result;
        if (!copyOut(buffer, &data, sizeof data)) return {idroid::darwin::EFAULT_, true};
        return {0};
    }

    // Common path attributes, following iDroid kernel/bsd_fs.cpp do_getattrlist.
    // Darwin packs fields on 4-byte boundaries. Each attrreference_t is
    // relative to itself and points past all requested fixed fields.
    Result pathAttributes(uint64_t path, uint64_t list, uint64_t dest, uint64_t size, uint64_t options,
                          bool bulk = false) {
        using namespace idroid::darwin;
        constexpr uint32_t name = 1, device = 2, fsid = 4, type = 8, object = 0x20;
        constexpr uint32_t created = 0x200, modified = 0x400, changed = 0x800, accessed = 0x1000;
        constexpr uint32_t owner = 0x8000, group = 0x10000, mode = 0x20000, fileID = 0x02000000;
        constexpr uint32_t fullPath = 0x08000000, returned = 0x80000000;
        constexpr uint32_t known = name | device | fsid | type | object | created | modified | changed |
                                   accessed | owner | group | mode | fileID | fullPath | returned;
        constexpr uint64_t noFollow = 1, reportFullSize = 4, packInvalid = 8, extended = 0x20;
        struct Attributes {
            uint16_t count, reserved;
            uint32_t common, volume, directory, file, fork;
        } attrs;
        static_assert(sizeof(Attributes) == 24);
        if (!copyIn(list, &attrs, sizeof attrs)) return {EFAULT_, true};
        if (attrs.count != 5) return {EINVAL_, true};
        if (ports.trace)
            std::fprintf(stderr, " attrs=%x/%x/%x/%x/%x", attrs.common, attrs.volume,
                         attrs.directory, attrs.file, attrs.fork);
        if (bulk && (attrs.common & (name | returned)) != (name | returned)) return {EINVAL_, true};
        if (attrs.volume || (options & ~(noFollow | reportFullSize | packInvalid | extended)))
            return {ENOTSUP_, true};
        // With RETURNED_ATTRS, omit unsupported fields unless their fixed
        // slots were explicitly requested. No unsupported bit is reported.
        if ((attrs.common & returned) && !(options & packInvalid)) {
            attrs.common &= known;
            attrs.directory = attrs.file = attrs.fork = 0;
        }
        if ((attrs.common & ~known) || attrs.directory || attrs.file || attrs.fork) return {ENOTSUP_, true};

        auto pack = [&](std::string_view requested, int32_t dir, size_t used) -> Result {
            // All mounts reject reparse points, including in parent components.
            auto fd = files.open(requested, 0, true, dir);
            if (fd.error) return fd;
            stat64_ info{};
            auto result = files.stat(fd.value, info);
            if (result.error) {
                files.close(fd.value);
                return result;
            }
            constexpr size_t fixedWords = 1 + 5 + 2 + 1 + 2 + 1 + 2 + 4 * 4 + 3 + 2 + 2;
            std::array<uint32_t, fixedWords + 2 * ((idroid::path::kMax + 3) / 4) + 1> words{};
            size_t next = 1;
            if (attrs.common & returned) {
                words[next] = attrs.common;
                next += 5;
            }
            size_t nameRef = next;
            if (attrs.common & name) next += 2;
            if (attrs.common & device) words[next++] = uint32_t(info.dev);
            if (attrs.common & fsid) {
                words[next++] = uint32_t(info.dev);
                words[next++] = files.volumeType(fd.value);
            }
            if (attrs.common & type) {
                // VREG, VDIR and VCHR are the vnode types exposed by Files.
                words[next++] = files.device(fd.value) ? 4 : (info.mode & 0170000) == 0040000 ? 2 : 1;
            }
            if (attrs.common & object) {
                words[next++] = uint32_t(info.ino);
                words[next++] = uint32_t(info.ino >> 32);
            }
            auto time = [&](const timespec_& value) {
                std::memcpy(words.data() + next, &value, sizeof value);
                next += sizeof value / sizeof(uint32_t);
            };
            if (attrs.common & created) time(info.birthtime);
            if (attrs.common & modified) time(info.mtime);
            if (attrs.common & changed) time(info.ctime);
            if (attrs.common & accessed) time(info.atime);
            bool owned = !files.readOnlyMount(fd.value) && !files.device(fd.value);
            if (attrs.common & owner) words[next++] = owned ? ports.kernel.uid : info.uid;
            if (attrs.common & group) words[next++] = owned ? ports.kernel.gid : info.gid;
            if (attrs.common & mode) words[next++] = info.mode;
            if (attrs.common & fileID) {
                words[next++] = uint32_t(info.ino);
                words[next++] = uint32_t(info.ino >> 32);
            }
            size_t pathRef = next;
            if (attrs.common & fullPath) next += 2;
            auto reference = [&](size_t index, std::string_view value) {
                words[index] = uint32_t((next - index) * 4);
                words[index + 1] = uint32_t(value.size() + 1);
                std::memcpy(words.data() + next, value.data(), value.size());
                next += (value.size() + 4) / 4;
            };
            if (attrs.common & name) reference(nameRef, files.leafName(fd.value));
            if (attrs.common & fullPath) reference(pathRef, files.guestPath(fd.value));
            files.close(fd.value);
            if (bulk) {
                // iDroid bsd_fs.cpp B_getattrlistbulk. Each record's length
                // includes its 8-byte padding. Never split a record across calls.
                size_t length = (next * 4 + 7) & ~size_t(7);
                if (length > size - used) return {ERANGE_, true};
                words[0] = uint32_t(length);
                memory.write(dest + used, words.data(), length);
                return {length};
            }
            auto length = std::min<uint64_t>(size, next * 4);
            if (length < sizeof(uint32_t)) return {0};
            words[0] = uint32_t(options & reportFullSize ? next * 4 : length);
            return copyOut(dest, words.data(), length) ? Result{0} : Result{EFAULT_, true};
        };
        if (!bulk) {
            std::string requested;
            auto read = copyPath(path, requested);
            return read.error ? read : pack(requested, AT_FDCWD_, 0);
        }
        if (size > maxMapped) return {EINVAL_, true};
        if (!accessible(dest, size, 2)) return {EFAULT_, true};
        size_t used = 0, count = 0;
        Result stop{};
        auto result = files.bulkEntries(path, used, [&](std::string_view leaf) {
            auto record = pack(leaf, int32_t(path), used);
            if (record.error) {
                if (record.value == ENOENT_) return true; // Removed during enumeration.
                stop = record;
                return false;
            }
            used += record.value;
            ++count;
            return true;
        });
        if (count) return {count};
        return stop.error ? stop : result;
    }

    Result changeTimes(uint64_t address, uint64_t values) {
        using namespace idroid::darwin;
        std::string path;
        auto read = copyPath(address, path);
        if (read.error) return read;
        FILETIME times[2];
        if (values) {
            // Darwin LP64 timeval has a 32-bit microsecond field.
            struct { int64_t sec; int32_t usec, padding; } input[2];
            static_assert(sizeof input == 32);
            if (!copyIn(values, input, sizeof input)) return {EFAULT_, true};
            constexpr int64_t epoch = 11644473600, frequency = 10000000;
            for (size_t i = 0; i < 2; ++i) {
                auto& value = input[i];
                if (value.usec < 0 || value.usec >= 1000000) return {EINVAL_, true};
                auto fraction = int64_t(value.usec) * 10;
                if (value.sec < -epoch || value.sec > (INT64_MAX - fraction) / frequency - epoch)
                    return {EOVERFLOW_, true};
                auto ticks = (value.sec + epoch) * frequency + fraction;
                times[i] = {DWORD(ticks), DWORD(ticks >> 32)};
            }
        } else {
            GetSystemTimeAsFileTime(&times[0]);
            times[1] = times[0];
        }
        return files.setTimes(path, times[0], times[1]);
    }

    Result changeMode(uint64_t target, uint32_t mode, bool byPath) {
        using namespace idroid::darwin;
        auto fd = byPath ? openFile(target, 0, true) : Result{target};
        if (fd.error) return fd;
        stat64_ info{};
        auto result = files.stat(fd.value, info);
        // Archive extractors reapply the archived mode after creating an
        // entry. Accept only an exact match on a guest-owned data file.
        // Changing mode bits would require persistent guest metadata.
        if (!result.error) {
            if (files.readOnlyMount(fd.value)) result = {EROFS_, true};
            else if (files.device(fd.value)) result = {EPERM_, true};
            else if ((info.mode & 07777) != (mode & 07777)) result = {ENOTSUP_, true};
        }
        if (byPath) files.close(fd.value);
        return result;
    }

    Result accessFile(uint64_t address, uint32_t mode, int32_t dir = idroid::darwin::AT_FDCWD_) {
        using namespace idroid::darwin;
        if (mode & ~7u) return {EINVAL_, true};
        auto file = openFile(address, 0, true, dir);
        if (file.error) return file;
        stat64_ info{};
        auto result = files.stat(file.value, info);
        bool sealed = files.readOnlyMount(file.value);
        bool owner = !sealed && !files.device(file.value);
        files.close(file.value);
        if (result.error) return result;
        if ((mode & 2) && sealed) return {EROFS_, true};
        // Match statFile's virtual ownership. The guest does not change
        // credentials, so real and effective IDs select the same bits.
        auto permission = uint32_t(info.mode) >> (owner ? 6 : 0);
        return (mode & ~permission) ? Result{EACCES_, true} : Result{0};
    }

    Result transfer(uint64_t fd, uint64_t addr, uint64_t length, bool writing,
                    const uint64_t* offset = nullptr, const uint64_t* guard = nullptr) {
        using namespace idroid::darwin;
        if (!files.allowed(fd, writing)) return {EBADF_, true};
        if (files.sharedObject(fd)) return {ENOTSUP_, true};
        if (files.stream(fd)) {
            if (offset) return {ESPIPE_, true};
            return network.transfer(*this, fd, {{addr, length}}, writing, 0, 0, guard);
        }
        if (writing) {
            auto valid = files.checkGuard(fd, true, guard);
            if (valid.error) return valid;
        }
        bool console = writing && files.console(fd);
        if (offset && (*offset > INT64_MAX || length > INT64_MAX - *offset)) return {EINVAL_, true};
        if (!length) return {0};
        if (!accessible(addr, length, writing ? 1 : 2)) return {EFAULT_, true};
        uint8_t chunk[4096];
        uint64_t done = 0;
        while (done < length) {
            size_t count = std::min<uint64_t>(sizeof chunk, length - done);
            if (writing) memory.read(addr + done, chunk, count);
            Result result{};
            if (console) {
                result.value = std::fwrite(chunk, 1, count, files.standardOutput(fd) ? stdout : stderr);
                if (!result.value) result = {EIO_, true};
            } else if (offset) result = files.transferAt(fd, writing, *offset + done, chunk, DWORD(count));
            else result = files.transfer(fd, writing, chunk, DWORD(count));
            if (result.error) {
                if (!done) return result;
                break;
            }
            if (!writing && result.value) memory.write(addr + done, chunk, result.value);
            done += result.value;
            if (result.value < count) break;
        }
        if (writing && done && !console) vnodes.fileChanged(files, fd, VnodeWatch::written);
        return {done};
    }

    Result transferVector(uint64_t fd, uint64_t address, int32_t count, bool writing) {
        using namespace idroid::darwin;
        // XNU sys_generic.c and uio_calculateresid_user. Snapshot the entire
        // ARM64 user_iovec array first: a read may overwrite a later entry.
        using IoVec = Network::IoVec;
        if (count <= 0 || count > 1024) return {EINVAL_, true}; // UIO_MAXIOV
        std::vector<IoVec> vectors(count);
        if (!copyIn(address, vectors.data(), vectors.size() * sizeof(IoVec))) return {EFAULT_, true};
        if (files.stream(fd)) return network.transfer(*this, fd, std::move(vectors), writing);
        uint64_t total = 0;
        for (auto& v : vectors) {
            if (v.length > INT64_MAX - total) return {EINVAL_, true};
            total += v.length;
        }

        uint64_t done = 0;
        for (auto& v : vectors) {
            // Reuse scalar descriptor, guard and memory checks. Do not touch
            // the next buffer after EOF or a short transfer.
            auto result = transfer(fd, v.base, v.length, writing);
            if (result.error) {
                if (done && (result.value == EINTR_ || result.value == EAGAIN_)) break;
                return result;
            }
            done += result.value;
            if (result.value < v.length) break;
        }
        return {done};
    }

    // Adapted from iDroid vm.cpp map_anon. Search the guest address space,
    // including cache ranges whose pages have not been faulted in yet.
    uint64_t freeRange(uint64_t size, uint64_t hint, uint64_t alignment, bool heap) const {
        auto lo = heap ? kHeapRangeLo : kGuestLo;
        auto hi = heap ? kHeapRangeHi : kDefaultRangeEnd;
        if (hint < lo || hint >= hi) hint = heap ? lo : kAllocHint;
        auto align = [alignment](uint64_t v) { return (v + alignment - 1) & ~(alignment - 1); };
        auto search = [&](uint64_t start) -> uint64_t {
            auto base = align(start);
            while (base <= hi - size) {
                if (cache && cache->overlaps(base, size)) {
                    base = align(cache->end());
                    continue;
                }
                auto it = pages.lower_bound(base);
                if (it == pages.end() || it->first >= base + size) return base;
                base = align(it->first + kPage);
            }
            return 0;
        };
        if (auto found = search(hint)) return found;
        return hint == lo ? 0 : search(lo);
    }

    enum : uint32_t { krSuccess = 0, krAddress = 1, krProtection = 2, krSpace = 3,
                      krArgument = 4, krUnsupported = 46 };

    uint32_t machAllocate(const Args& a, bool map) {
        if (a[0] != idroid::ipc::kTaskName) return krArgument;
        uint64_t address;
        if (!accessible(a[1], sizeof address, 3) || !copyIn(a[1], &address, sizeof address))
            return krAddress;
        if (map && (a[4] & 0x4000) && a[1] + sizeof address > address &&
            (a[1] < address || a[1] - address < round_up(a[2]))) return krArgument;
        auto result = mapAnonymous(address, a[2], map ? a[3] : 0, uint32_t(a[map ? 4 : 3]),
                                   map ? uint32_t(a[5]) : 3u, 3);
        if (!result) memory.write(a[1], &address, sizeof address);
        return result;
    }

    static constexpr uint32_t purgeable = 2; // XNU VM_FLAGS_PURGABLE

    void makePurgeable(uint64_t address, uint64_t size) {
        auto state = std::make_shared<uint32_t>(0);
        for (auto p = address; p < address + size; p += kPage) pages.at(p).purgeState = state;
    }

    // Incoming session sections own page-aligned, zero-padded storage. Keep
    // the lease with each mapped page, including after a partial unmap.
    uint32_t mapSessionView(uint64_t& address, uint32_t length, std::shared_ptr<void> view) {
        if (!length || !view || !memory.supportsSharedFiles()) return krUnsupported;
        auto size = round_up(length);
        uint64_t base = 0;
        if (auto error = prepareMapping(base, size, 0, 1)) return error;
        reserve(base, size, 3, {}, true, 3, {}, std::move(view));
        address = base;
        return krSuccess;
    }

    uint32_t mapAnonymous(uint64_t& address, uint64_t length, uint64_t mask,
                          uint32_t flags, uint32_t prot, uint32_t maximum, Bytes initial = {}) {
        if (ports.trace) std::fprintf(stderr, " addr=%llx size=%llx mask=%llx flags=%x prot=%u/%u",
            (unsigned long long)address, (unsigned long long)length, (unsigned long long)mask,
            flags, prot, maximum);
        if (prot > 3 || maximum > 7 || (prot & ~maximum)) return krProtection;
        if (!length || length > UINT64_MAX - (kPage - 1)) return krArgument;
        auto size = round_up(length);
        constexpr uint32_t permanent = 0x80; // XNU vm_statistics.h
        if ((flags & permanent) && (flags & purgeable)) return krArgument;
        if ((flags & permanent) && (flags & overwrite) && cache && range_in_guest(address, size) &&
            cache->overlaps(address, size)) {
            if (flags & ~(0xff000000u | permanent | overwrite)) return krArgument;
            if (mask >= guest_hi() || address % kPage || (address & mask)) return krAddress;
            return replaceCacheData(address, size, prot, maximum);
        }
        if (auto error = prepareMapping(address, size, mask, flags & ~(purgeable | permanent))) return error;
        reserve(address, size, prot, initial, !(flags & permanent), maximum & 3);
        if (flags & permanent)
            for (auto p = address; p < address + size; p += kPage) pages.at(p).permanent = true;
        if (flags & purgeable) makePurgeable(address, size);
        return krSuccess;
    }

    // ioswine vm.c: WTF replaces writable shared-cache data with private
    // anonymous pages before permanently lowering their maximum protection.
    // Keep Unicorn's virtual-to-physical slots stable and the cache file intact.
    uint32_t replaceCacheData(uint64_t address, uint64_t size, unsigned prot, unsigned maximum) {
        if (size > maxMapped) return krSpace;
        size_t cold = 0;
        for (auto p = address; p < address + size; p += kPage) {
            unsigned initial, limit;
            if (!cache->permissions(p, initial, limit) || initial != 3 || (maximum & ~limit))
                return krProtection;
            Page current{};
            if (auto it = pages.find(p); it != pages.end()) current = it->second;
            else {
                if (!cachePage(p, current)) return krAddress;
                ++cold;
            }
            if (current.permanent || (maximum & ~current.maximum) || !(current.prot & 2))
                return krProtection;
        }
        if (cold > cachePageLimit - cachePages) return krSpace;
        std::array<uint8_t, kPage> zero{};
        for (auto p = address; p < address + size; p += kPage) {
            if (pages.contains(p)) memory.write(p, zero.data(), zero.size());
            else {
                memory.map(p, kPage, prot, zero);
                ++cachePages;
            }
            pendingCache.erase(p);
            auto& page = pages[p];
            page = Page{prot, maximum, false};
            page.permanent = true;
        }
        memory.protect(address, size, prot);
        return krSuccess;
    }

    uint32_t purgeControl(const Args& a) {
        if (a[0] != idroid::ipc::kTaskName || a[2] > 1) return krArgument;
        auto it = pages.find(round_down(a[1]));
        if (it == pages.end()) return krAddress;
        auto state = it->second.purgeState;
        if (!state) return krArgument;
        auto previous = *state;
        if (!accessible(a[3], sizeof previous, 2)) return krAddress;
        if (!a[2]) {
            // XNU vm_purgable.h. A volatile object may retain its contents
            // indefinitely. Explicit EMPTY discards all remaining pages.
            uint32_t requested;
            if (!copyIn(a[3], &requested, sizeof requested)) return krAddress;
            constexpr uint32_t mode = 3, empty = 2, options = 0x13770;
            if ((requested & ~(mode | options)) || (requested & mode) == mode) return krArgument;
            requested &= mode;
            if (requested == empty) {
                for (const auto& [addr, page] : pages)
                    if (page.purgeState == state && !(page.prot & 2)) return krProtection;
                std::array<uint8_t, kPage> zero{};
                for (const auto& [addr, page] : pages)
                    if (page.purgeState == state) memory.write(addr, zero.data(), zero.size());
            }
            if (!requested || previous != empty) *state = requested;
        }
        memory.write(a[3], &previous, sizeof previous);
        return krSuccess;
    }

    static constexpr uint32_t overwrite = 0x4000;
    uint32_t prepareMapping(uint64_t& address, uint64_t size, uint64_t mask, uint32_t flags) {
        if (flags & ~(0xff000001u | overwrite)) return krUnsupported;
        if ((flags & overwrite) && (flags & 1)) return krArgument;
        if (size > maxMapped || (!(flags & overwrite) && size > privateAvailable()))
            return krSpace;
        if (mask >= guest_hi()) return krSpace;
        auto alignment = std::max(kPage, std::bit_ceil(mask + 1));
        if (flags & 1) {
            address = freeRange(size, address, alignment, is_heap_tag(flags >> 24));
            if (!address) return krSpace;
        } else {
            if (address < kGuestLo || address % alignment) return krAddress;
            if (!range_in_guest(address, size) || (cache && cache->overlaps(address, size))) return krSpace;
            auto it = pages.lower_bound(address);
            if (flags & overwrite) {
                size_t replacedPrivate = 0;
                auto first = it;
                for (; it != pages.end() && it->first < address + size; ++it) {
                    if (!it->second.releasable) return krProtection;
                    if (!it->second.media) ++replacedPrivate;
                }
                if (size > privateAvailable(replacedPrivate)) return krSpace;
                if (first != it) {
                    auto result = machChange({idroid::ipc::kTaskName, address, size}, true);
                    if (result) return result;
                }
            } else if (it != pages.end() && it->first < address + size) return krSpace;
        }
        return krSuccess;
    }

    // mach_vm_remap(copy=false) keeps the memory object alive independently
    // of either virtual address. Promote ordinary data pages to the same
    // pointer-backed mappings used for MAP_SHARED, once per source page.
    using SharedPages = std::vector<std::shared_ptr<void>>;
    uint32_t capturePages(uint64_t source, uint64_t size, SharedPages& backing,
                          uint32_t& access, bool masked, std::shared_ptr<SharedEntry>* section = nullptr,
                          uint64_t* sessionAddress = nullptr) {
        if (!memory.supportsSharedFiles()) return krUnsupported;
        if (!range_in_guest(source, size)) return krAddress;
        bool fresh = true;
        for (auto p = source; p < source + size; p += kPage) {
            if (!pages.contains(p)) return krAddress;
            const auto& page = pages.at(p);
            if (masked) access &= page.prot;
            if (!(access & 1) || (access & ~page.prot)) return krProtection;
            // A read-only memory entry can observe the owner's purgeable
            // buffer. Only the source mapping controls its purge state.
            if (page.purgeState && (!section || access != 1)) return krUnsupported;
            if (!page.releasable || page.permanent || page.media || (page.maximum & 4))
                return krUnsupported;
            if (page.view) fresh = false;
        }
        std::shared_ptr<void> transport;
        if (fresh && sessionAddress && pages.at(source).purgeState) {
            transport = ports.readerMapping(*sessionAddress, uint32_t(size));
            if (!transport) return krSpace;
        } else if (section && fresh) {
            IpcHandle handle(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(size), nullptr));
            *section = SharedEntry::map(std::move(handle), uint32_t(size), 3);
            if (!*section) return krSpace;
            (*section)->protection = access;
        }
        struct alignas(64) Storage { uint8_t bytes[kPage]; };
        backing.reserve(size / kPage);
        for (auto p = source; p < source + size; p += kPage) {
            const auto& page = pages.at(p);
            if (page.view) backing.push_back(page.view);
            else if (transport || (section && *section)) {
                auto& view = transport ? transport : (*section)->view;
                auto data = static_cast<uint8_t*>(view.get()) + (p - source);
                memory.read(p, data, kPage);
                backing.emplace_back(view, data);
            }
            else {
                auto storage = std::make_shared<Storage>();
                memory.read(p, storage->bytes, kPage);
                backing.emplace_back(storage, storage->bytes);
            }
        }
        return krSuccess;
    }
    void promotePages(uint64_t source, uint64_t size, std::span<const std::shared_ptr<void>> backing) {
        auto first = pages.lower_bound(source), last = pages.lower_bound(source + size);
        while (first != last) {
            if (first->second.view) { ++first; continue; }
            // Unmap each run once: splitting a large Unicorn region one
            // page at a time would repeatedly copy its unmodified suffix.
            auto start = first->first, end = start;
            auto it = first;
            do {
                end += kPage;
                ++first;
            } while (first != last && first->first == end && !first->second.view);
            memory.unmap(start, end - start);
            for (; it != first; ++it) {
                auto& page = it->second;
                page.view = backing[(it->first - source) / kPage];
                memory.mapShared(it->first, kPage, page.prot, page.view.get());
            }
        }
    }
    uint32_t mapPages(uint64_t& address, uint64_t size, uint64_t mask, uint32_t flags,
                      uint32_t prot, uint32_t maximum, std::span<const std::shared_ptr<void>> backing,
                      uint64_t source = 0) {
        if (auto error = prepareMapping(address, size, mask, flags)) return error;
        if (source) promotePages(source, size, backing);
        for (size_t i = 0; i < backing.size(); ++i)
            reserve(address + i * kPage, kPage, prot, {}, true, maximum, {}, backing[i]);
        return krSuccess;
    }

    uint32_t remap(uint64_t& address, uint64_t length, uint64_t mask, uint32_t flags,
                   uint64_t source, bool copy, bool modern, uint32_t& prot, uint32_t& maximum) {
        if (ports.trace) std::fprintf(stderr, " remap=%llx->%llx size=%llx mask=%llx flags=%x copy=%d prot=%u/%u",
            (unsigned long long)source, (unsigned long long)address, (unsigned long long)length,
            (unsigned long long)mask, flags, int(copy), prot, maximum);
        constexpr uint32_t returnData = 0x100000;
        auto offset = modern || (flags & returnData) ? source % kPage : 0;
        source = round_down(source);
        if (!length || length > maxMapped - offset) return krArgument;
        auto size = round_up(length + offset);
        if (!range_in_guest(source, size)) return krAddress;
        uint32_t current = 7, limit = 7;
        bool mutableSource = false;
        for (auto p = source; p < source + size; p += kPage) {
            if (!pages.contains(p) && !pageIn(p, 0)) return krAddress;
            auto& page = pages.at(p);
            current &= page.prot;
            limit &= page.maximum;
            mutableSource |= (page.maximum & 2) != 0 || bool(page.view);
        }
        if (!(current & 1)) return krProtection;
        if (!modern) {
            prot = current;
            maximum = limit;
        }
        if (maximum > 7 || (maximum & 6) == 6 || (prot & ~maximum) ||
            ((maximum & 4) && (!(limit & 4) || !memory.canMapGuestCode())) ||
            (!copy && ((prot & ~current) || (maximum & ~limit)))) return krProtection;
        if (!(flags & overwrite) && size > privateAvailable()) return krSpace;
        if (!copy && mutableSource) {
            SharedPages backing;
            uint32_t access = 1;
            if (auto error = capturePages(source, size, backing, access, false)) return error;
            if (auto error = mapPages(address, size, mask, flags & ~returnData, prot, maximum, backing, source))
                return error;
            address += offset;
            return krSuccess;
        }
        std::vector<uint8_t> data(size);
        if (!copyIn(source, data.data(), data.size())) return krProtection;
        if (auto error = prepareMapping(address, size, mask, flags & ~returnData)) return error;
        reserve(address, size, prot, data, true, maximum);
        address += offset;
        return krSuccess;
    }

    uint32_t protectPages(uint64_t base, uint64_t size, unsigned prot, bool maximum) {
        // Validate the entire range without faulting in or signing its pages.
        // Unicorn flushes the virtual TLB and jump cache on protection
        // changes. A repeated request needs neither a flush nor a page split.
        bool changed = false;
        for (auto p = base; p < base + size; p += kPage) {
            Page page;
            if (auto it = pages.find(p); it != pages.end()) page = it->second;
            else if (!cachePage(p, page)) return krAddress;
            if (prot & ~page.maximum) return krProtection;
            changed |= (maximum ? page.maximum : page.prot) != prot;
        }
        if (!changed) return krSuccess;
        // Downgrading the maximum also clamps current rights. Protect whole
        // runs of like pages: splitting a large bitmap page by page makes
        // Unicorn repeatedly copy its tail and rebuild the address space.
        residentRuns(base, base + size, [&](uint64_t start, uint64_t length, unsigned current) {
            if (!maximum || (current & ~prot))
                memory.protect(start, length, maximum ? current & prot : prot);
        }, maximum);
        for (auto p = base; p < base + size; p += kPage) {
            auto it = pages.find(p);
            const bool resident = it != pages.end();
            Page original{};
            if (!resident) cache->permissions(p, original.prot, original.maximum);
            auto& page = resident ? it->second : pendingCache.try_emplace(p, original).first->second;
            if (maximum) {
                page.maximum = prot;
                page.prot &= prot;
            } else page.prot = prot;
            if (!resident && page.maximum == original.maximum && page.prot == original.prot)
                pendingCache.erase(p);
        }
        return krSuccess;
    }

    uint32_t machChange(const Args& a, bool release) {
        if (a[0] != idroid::ipc::kTaskName) return krArgument;
        if (!a[2]) return krSuccess;
        if (!range_in_guest(a[1], a[2])) return krAddress;
        auto base = round_down(a[1]), end = round_up(a[1] + a[2]);
        if (!release) {
            // VM_PROT_COPY requests a private mapping. Guest pages already
            // belong to this process, and the original backing file stays intact.
            constexpr uint64_t copy = 0x10;
            if (a[4] & copy) {
                for (auto it = pages.lower_bound(base); it != pages.end() && it->first < end; ++it)
                    if (it->second.view) return krUnsupported;
            }
            auto prot = a[4] & ~copy;
            if (prot > 7 || (prot & 6) == 6) return krProtection;
            return protectPages(base, end - base, unsigned(prot), a[3] != 0);
        }
        auto first = pages.lower_bound(base), last = pages.lower_bound(end);
        // XNU leaves a no-access reservation when removing permanent pages.
        if (first != last && first->second.permanent) {
            for (auto p = base; p < end; p += kPage) {
                auto it = pages.find(p);
                if (it == pages.end() || !it->second.permanent) return krProtection;
            }
            return protectPages(base, end - base, 0, true);
        }
        if (cache && cache->overlaps(base, end - base)) return krProtection;
        for (auto it = first; it != last; ++it)
            if (!it->second.releasable) return krProtection;
        residentRuns(base, end, [&](uint64_t start, uint64_t length, unsigned) { memory.unmap(start, length); });
        for (auto it = first; it != last; ++it) {
            if (it->second.charged) --chargedPages;
            if (!it->second.media) continue;
            --mediaPages;
            if (!it->second.source) --loadedMediaPages;
        }
        pages.erase(first, last);
        return krSuccess;
    }

    Result validateLibrary(uint64_t fd, uint32_t command, uint64_t arg) {
        using namespace idroid::darwin;
        if (!files.allowed(fd, false)) return {EBADF_, true};
        if (!files.readOnlyMount(fd)) return {EACCES_, true};
        // F_ADDFILESIGS_RETURN and F_CHECK_LV both begin with the file offset
        // of the selected architecture. Only trusted read-only mounts can load
        // guest libraries. CodeDirectory hashes check integrity, not identity.
        uint64_t fields[3];
        if (!copyIn(arg, fields, sizeof fields)) return {EFAULT_, true};
        auto [start, offset, size] = fields;
        if (command == 59) { // F_ADDSIGS uses a guest pointer to a detached SuperBlob.
            if (!processTrust || application) return {EACCES_, true};
            if (start || !size || size > (64u << 20)) return {EINVAL_, true};
            stat64_ info{};
            auto status = files.stat(fd, info);
            if (status.error) return status;
            if (info.size <= 0 || uint64_t(info.size) > maxMapped) return {EINVAL_, true};
            std::vector<uint8_t> blob(size), data(size_t(info.size));
            if (!copyIn(offset, blob.data(), blob.size())) return {EFAULT_, true};
            if (ports.trace && size >= 8) std::fprintf(stderr, " detached=%zu/%x size=%zu",
                blob.size(), codesign::be32(blob.data()), data.size());
            auto read = files.readAt(fd, 0, data.data(), DWORD(data.size()));
            if (read.error) return read;
            if (read.value != data.size()) return {EIO_, true};
            if (!codesign::verifiedDetachedSignature(data, blob, processTrust.get())) return {EACCES_, true};
            files.registerCode(fd, 0, data.size());
            if (ports.trace) std::fprintf(stderr, " verified-detached=%zu", data.size());
            return {0};
        }
        if (command == 98)
            return files.registeredCode(fd, start) ? Result{0} : Result{EACCES_, true};
        if (!accessible(arg, sizeof start, 2)) return {EFAULT_, true};
        if (offset > maxMapped || !size || size > maxMapped - offset) return {EINVAL_, true};
        stat64_ info{};
        auto status = files.stat(fd, info);
        if (status.error) return status;
        if (info.size < 0 || start > uint64_t(info.size) || offset + size > uint64_t(info.size) - start)
            return {EINVAL_, true};
        std::vector<uint8_t> bytes(offset + size);
        auto read = files.readAt(fd, start, bytes.data(), DWORD(bytes.size()));
        if (read.error) return read;
        if (read.value != bytes.size()) return {EIO_, true};
        auto limit = signedRange(bytes, offset, size);
        if (!limit) return {EACCES_, true};
        if (!copyOut(arg, &*limit, sizeof *limit)) return {EFAULT_, true};
        files.registerCode(fd, start, *limit);
        return {0};
    }

    Result allocate(const Args& a) {
        using namespace idroid::darwin;
        constexpr unsigned mapResilientMedia = 0x4000, mapUnix03 = 0x40000;
        bool shared = a[3] & MAP_SHARED_;
        if (!a[1] || a[1] > maxMapped || a[2] > 7 || shared == bool(a[3] & MAP_PRIVATE_) ||
            (a[3] & ~uint64_t(MAP_SHARED_ | MAP_PRIVATE_ | MAP_FIXED_ | MAP_ANON_ |
                              MAP_NORESERVE_ | mapResilientMedia | mapUnix03)))
            return {EINVAL_, true};
        bool fixed = a[3] & MAP_FIXED_, file = !(a[3] & MAP_ANON_);
        // XNU kern_mman.c ignores MAP_RESILIENT_MEDIA for shared mappings.
        // A private resource can instead supply zeroes for unavailable pages.
        bool resilient = !shared && (a[3] & mapResilientMedia);
        if (resilient && !file) return {EINVAL_, true};
        if (resilient && (a[2] & 6)) return {EACCES_, true};
        if ((fixed && (a[0] % kPage || !range_in_guest(a[0], a[1]))) ||
            (file ? a[5] % kPage : a[5])) return {EINVAL_, true};
        if (file && !files.allowed(a[4], false)) return {EBADF_, true};
        if (file && !files.sharedObject(a[4]) && (files.device(a[4]) || files.stream(a[4]))) return {ENXIO_, true};
        // XNU kern_mman.c accepts VM tags and allocation flags in the
        // 32-bit fd for MAP_ANON. ImageIO requests tagged purgeable pages.
        uint32_t vmFlags = file || uint32_t(a[4]) == UINT32_MAX ? 0 : uint32_t(a[4]);
        constexpr uint32_t allowed = 0xff000000u | 0x70000 | 4 | purgeable;
        if (vmFlags & ~allowed) return {EINVAL_, true};
        // All threads in this task already share its anonymous pages.
        bool sharedFile = shared && file;
        if (file && !shared && files.sharedObject(a[4])) return {EINVAL_, true};
        bool live = sharedFile && !files.readOnlyMount(a[4]);
        if (sharedFile && (a[2] & 2) && !files.allowed(a[4], true)) return {EACCES_, true};
        if (live && !memory.supportsSharedFiles()) return {ENOTSUP_, true};
        bool executable = a[2] & 4;
        if (executable && ((a[2] & 2) || !file || !files.readOnlyMount(a[4]) || !memory.canMapGuestCode()))
            return {EACCES_, true};
        if (executable && !files.allowsCodeRange(a[4], a[5], round_up(a[1]))) return {EACCES_, true};
        auto size = round_up(a[1]);
        auto base = fixed ? a[0] : freeRange(size, a[0], kPage, !file);
        if (!base) return {ENOMEM_, true};
        const bool lazy = resilient && files.readOnlyMount(a[4]) && memory.canPageIn();
        size_t replaced = 0, replacedMedia = 0;
        if (fixed) {
            if (cache && cache->overlaps(base, size)) return {EACCES_, true};
            for (auto it = pages.lower_bound(base); it != pages.end() && it->first < base + size; ++it) {
                if (!it->second.releasable) return {EACCES_, true};
                ++replaced;
                if (it->second.media) ++replacedMedia;
            }
        }
        if (size > (lazy ? mediaAvailable(replacedMedia) : privateAvailable(replaced - replacedMedia)))
            return {ENOMEM_, true};
        // Stage the replacement first. A failed read must leave dyld's
        // reservation and its contents intact. Ordinary mappings allow only
        // the final page to be padded.
        std::vector<uint8_t> bytes;
        std::shared_ptr<Files::Media> media;
        std::shared_ptr<void> view;
        if (live) {
            auto mapped = files.sharedView(a[4], a[5], size, a[2] & 2, view);
            if (mapped.error) return mapped;
        } else if (lazy) {
            auto opened = files.openMedia(a[4], base, a[5], size, media);
            if (opened.error) return opened;
        } else if (file) {
            bytes.resize(size);
            auto read = files.readAt(a[4], a[5], bytes.data(), DWORD(size));
            if (resilient && read.error && read.value == EIO_) {
                // Limit a media error to the affected guest page. Propagate
                // invalid descriptors, invalid offsets and permission errors.
                for (uint64_t off = 0; off < size; off += kPage) {
                    auto page = files.readAt(a[4], a[5] + off, bytes.data() + off, DWORD(kPage));
                    if (page.error && page.value != EIO_) return page;
                    auto valid = page.error ? 0 : page.value;
                    std::memset(bytes.data() + off + valid, 0, kPage - valid);
                }
            } else {
                if (read.error) return read;
                if (!resilient && read.value <= size - kPage) return {EINVAL_, true};
                bytes.resize(read.value);
            }
        }
        if (replaced && machChange({idroid::ipc::kTaskName, base, size}, true) != krSuccess)
            return {EACCES_, true};
        auto maximum = executable ? 5 : ((sharedFile && !(a[2] & 2)) || resilient) ? 1 : 3;
        reserve(base, size, unsigned(a[2]), bytes, true, maximum, std::move(media), std::move(view));
        if (vmFlags & purgeable) makePurgeable(base, size);
        return {base};
    }

    Result advise(uint64_t base, uint64_t length, int behavior) {
        using namespace idroid::darwin;
        // XNU bsd/sys/mman.h. Like iDroid, keep FREE and FREE_REUSABLE
        // contents until there is pressure. ZERO is an immediate guarantee.
        constexpr int zero = 11;
        if ((behavior < 0 || behavior > 5) && behavior != 7 && behavior != 8 && behavior != zero)
            return {EINVAL_, true};
        if (!length) return {0};
        if (!range_in_guest(base, length)) return {EINVAL_, true};
        auto start = round_down(base), end = round_up(base + length);
        // Validate the entire request before changing even the first page.
        // In particular, never zero a Windows shared file or loader memory.
        for (auto p = start; p < end; p += kPage) {
            auto it = pages.find(p);
            if (it == pages.end()) {
                Page rights{};
                if (!cache || !cache->permissions(p, rights.prot, rights.maximum)) return {EINVAL_, true};
                if (behavior == zero) return {EPERM_, true};
                continue;
            }
            const auto& page = it->second;
            if (behavior == zero) {
                if (!(page.prot & 2) || !page.releasable) return {EPERM_, true};
                if (page.view || page.media) return {ENOTSUP_, true};
            }
        }
        if (behavior == zero) {
            static constexpr std::array<uint8_t, kPage> empty{};
            for (auto p = start; p < end; p += kPage) memory.write(p, empty.data(), empty.size());
        }
        return {0};
    }

    Result change(uint64_t base, uint64_t length, uint64_t prot, bool release) {
        using namespace idroid::darwin;
        if (base % kPage || !length || length > maxMapped || (!release && prot > 7))
            return {EINVAL_, true};
        auto size = round_up(length);
        if (!accessible(base, size, 0, true, true)) return {ENOMEM_, true};
        if (release) {
            if (machChange({idroid::ipc::kTaskName, base, size}, true) != krSuccess)
                return {EACCES_, true};
        } else if (protectPages(base, size, unsigned(prot), false) != krSuccess)
            return {EACCES_, true};
        return {0};
    }

public:
    // One Windows app process hosts one guest. PID 1 is reserved for launchd.
    explicit Process(Memory& mem) : ports(GetCurrentProcessId()), memory(mem) {}
    bool waiting() const {
        return locks.blocking || ports.blocking || network.blocking ||
            threads[current].signalWait || threads[current].childWait.has_value();
    }
    static Result semaphoreResult(uint32_t kr) {
        using namespace idroid::darwin;
        if (!kr) return {0};
        if (kr == 49) return {ETIMEDOUT_, true};
        if (kr == 14) return {EINTR_, true};
        return {EINVAL_, true};
    }
    bool wakePending() const { return !locks.completed.empty() || ports.receiverReady(); }
    bool awaitingService() const { return ports.awaitingService(); }
    std::optional<system_process::CriticalExit> criticalChildExit() const noexcept {
        return children ? children->criticalExit() : std::nullopt;
    }
    void checkPortHardLimit(size_t previous) const {
        if (!portHardLimit || previous <= portHardLimit) return;
        const auto count = ports.ipcEntries();
        if (count <= previous) return;
        // XNU reports this via a fatal port after the allocation. There is
        // no resource-report recipient in this system session, so the final
        // reference is released before the worker can return to guest code.
        throw system_process::SignaledExit(system_process::GuestSignal::kill, false,
            "guest IPC port hard limit " + std::to_string(portHardLimit) + " exceeded by PID " +
            std::to_string(ports.selfPid) + " (" + std::to_string(count) + " entries)");
    }
    // Only idle CPUs sleep here. A service reply may arrive sooner than
    // either the next guest timer or the process execution deadline.
    void waitForEvent(std::chrono::steady_clock::time_point next,
                      std::chrono::steady_clock::time_point deadline, bool cancellable) {
        using namespace std::chrono;
        auto now = steady_clock::now();
        const bool awaitingCritical = children && children->awaitingCriticalExit();
        if (auto fatal = criticalChildExit()) throw fatal->failure();
        if (!awaitingCritical && next == steady_clock::time_point::max())
            throw std::runtime_error("no runnable guest threads");
        if (now >= deadline || (!awaitingCritical && !awaitingService() && next >= deadline))
            throw std::runtime_error("guest wait exceeds execution budget");
        auto wake = std::min(next, deadline);
        if (cancellable) wake = std::min(wake, now + milliseconds(25));
        if (wake <= now) return;
        if (awaitingService()) ports.waitForService(wake);
        else if (children && (awaitingCritical ||
            std::ranges::any_of(threads, [](const auto& t) { return t.childWait.has_value(); })))
            children->idleUntil(wake);
        else std::this_thread::sleep_until(wake);
    }
    template<class Notify>
    auto pollWaits(Notify notify) {
        if (auto fatal = criticalChildExit()) throw fatal->failure();
        ports.blocking = locks.blocking = false;
        auto previousEntries = portHardLimit ? ports.ipcEntries(portHardLimit) : 0;
        ports.fireTimers();
        auto next = ports.pollReceivers(*this, [&](size_t thread, uint32_t value) {
            notify(thread, std::exchange(threads[thread].bsdSemaphore, false)
                ? semaphoreResult(value) : Result{value});
            checkPortHardLimit(previousEntries);
            if (portHardLimit) previousEntries = ports.ipcEntries(portHardLimit);
        });
        checkPortHardLimit(previousEntries);
        next = std::min({next, locks.expire(), ports.nextTimer(), network.pollWaits(notify)});
        while (!locks.completed.empty()) {
            auto [index, result] = locks.completed.front();
            locks.completed.pop_front();
            notify(index, result);
        }
        for (size_t index = 0; index < threads.size(); ++index) {
            auto& wait = threads[index].childWait;
            if (!wait) continue;
            if (auto result = waitChild(*wait)) {
                wait.reset();
                notify(index, *result);
            } else {
                next = std::min(next, std::chrono::steady_clock::now() + std::chrono::milliseconds(10));
            }
        }
        return next;
    }
    size_t threadLimit() const { return threads.size(); }
    size_t workerEnd() const { return firstPthread; }
    size_t newPthread() const { return pendingPthread; }
    bool pthreadExited() { return std::exchange(retired, false); }
    uint64_t synchronization() const { return ports.kernel.synchronization; }
    uint64_t restartPC(uint64_t pc) const { return ports.kernel.restartPC(pc); }
    bool atThreadLimit() const {
        return membership.threadLimit &&
            1u + std::count_if(threads.begin() + 1, threads.end(),
                [](const auto& t) { return t.tsd != 0; }) >= membership.threadLimit;
    }
    bool workPending() { return (!atThreadLimit() || idleWorkers) && work.pending(*this); }
    auto nextTimer() const { return std::min(work.nextTimer(), ports.nextTimer()); }
    size_t idleWorkers = 0;
    bool workerReturned() {
        if (!work.takeReturn()) return false;
        ++idleWorkers;
        return true;
    }
    void switchThread(size_t index) {
        threads[current].port = ports.currentThread();
        current = index;
        ports.selectThread(threads.at(current).port);
        memory.threadPointer(threads[current].tsd);
    }

    struct Upcall { uint64_t pc, sp; Args args; };
    Upcall startPthread() {
        pendingPthread = 0;
        return {thread.threadStart, pthreadArguments[4], pthreadArguments};
    }
    Upcall startWorker() {
        // Darwin pthread layout and priority conversion follow iDroid threads.cpp.
        constexpr uint64_t stackSize = 512 * 1024, pthreadOffset = 12 * 1024;
        auto& state = threads[current];
        auto request = work.take(current, *this);
        if (!current || !request) throw std::runtime_error("missing workqueue request");
        bool reuse = state.stack != 0;
        if (reuse) --idleWorkers;
        if (!reuse) {
            auto size = round_up(kPage + stackSize + pthreadOffset + thread.size);
            auto base = freeRange(size, 0, kPage, false);
            if (!base || size > privateAvailable())
                throw std::runtime_error("worker stack exceeds memory budget");
            reserve(base, kPage, 0, {}, false);
            state.stack = base + kPage;
            reserve(state.stack, size - kPage, 3, {}, false);
        }
        auto self = state.stack + stackSize + pthreadOffset;
        state.tsd = self + thread.tsdOffset;
        memory.threadPointer(state.tsd);
        if (!ports.currentThread() && !ports.threadSelf())
            throw std::runtime_error("worker thread port unavailable");
        uint64_t port = ports.currentThread();
        memory.write(state.tsd + thread.portOffset, &port, sizeof port);
        auto pp = request->priority;
        auto bits = (pp >> 8) & 0x3fffu;
        auto qos = bits ? std::countr_zero(bits) + 1u : 4u;
        state.qos = pp;
        unsigned flags = 0x40000 | 0x200000; // NEWSPI, TSD_BASE_SET
        if (reuse) flags |= 0x20000;
        if (request->manager) flags |= 0x100000;
        else {
            flags |= 0x4000 | qos;
            if (pp & 0x80000000) flags |= 0x10000; // overcommit
            if (pp & 0x08000000) flags |= 0x1000000; // cooperative
        }
        auto& events = request->events;
        uint64_t list = 0;
        uint64_t top = self;
        if (!events.empty()) {
            if (events.size() > 16) throw std::runtime_error("oversized kevent batch");
            flags |= 0x80000;
            list = self - 16 * sizeof(Workqueue::Event);
            top = list;
            if (request->loop) {
                flags |= 0x400000; // WQ_FLAG_THREAD_WORKLOOP
                memory.write(list - 8, &request->loop, sizeof request->loop);
                top -= 16;
            }
            auto bottom = top - 32 * 1024;
            for (auto& e : events)
                if (Workqueue::shouldReceive(e)) ports.deliver(*this, e, top, bottom);
            memory.write(list, events.data(), events.size() * sizeof(Workqueue::Event));
        }
        return {thread.workqueueStart, top & ~15ull,
                {self, port, state.stack, list, flags, events.size()}};
    }
    std::optional<unsigned> pageProtection(uint64_t addr, bool reading = false, bool writing = false) {
        auto it = pages.find(round_down(addr));
        if (it == pages.end()) return {};
        if (reading && (it->second.prot & 1) && it->second.source) loadMedia(it->first, it->second);
        if (membership.memoryLimitMB && (it->second.prot & 2)) {
            if (writing) chargePrivate(it->first, it->second);
            if (reading && !it->second.charged) return it->second.prot & ~2u;
        }
        return it->second.prot;
    }
    bool pageIn(uint64_t addr, unsigned access) {
        auto base = round_down(addr);
        if (auto it = pages.find(base); it != pages.end()) {
            // A lazy media reservation already has logical permissions but
            // no backing in the CPU page table until its first read.
            if (access != 1 || !it->second.source || !(it->second.prot & 1)) return false;
            loadMedia(base, it->second);
            return true;
        }
        if (!cache) return false;
        std::array<uint8_t, kPage> page;
        Page rights;
        if (!cachePage(base, rights) || (rights.prot & access) != access) return false;
        if (cachePages >= cachePageLimit)
            throw std::runtime_error("shared cache exceeds resident memory budget (" +
                                     std::to_string(cachePageLimit * kPage / (1u << 20)) + " MiB)");
        if (!cache->readPage(base, page)) return false;
        memory.map(base, kPage, rights.prot, page);
        pages.emplace(base, rights);
        ++cachePages;
        if (ports.trace && !(cachePages % 1024))
            std::fprintf(stderr, " resident_pages=%zu cache_pages=%zu\n",
                         pages.size() - mediaPages + loadedMediaPages, cachePages);
        pendingCache.erase(base);
        return true;
    }
    bool exited = false;
    int status = 0;
    uint64_t sp = 0, argv = 0, envp = 0, apple = 0;

    void load(const Image& image, Bytes file, std::span<const std::string> args, const Mounts& paths = {}) {
        files.mount(paths);
        replaceImage = paths.replaceImage;
        network.mode = paths.network;
        uniqueInfo.uuid = image.uuid;
        uniqueInfo.unique = paths.processUniqueId ? paths.processUniqueId : system_process::makeProcessUniqueId();
        uniqueInfo.parent = paths.parentUniqueId;
        uniqueInfo.parentVersion = int32_t(paths.parentVersion);
        executablePath = paths.executableName;
        ports.trace = image.trace;
        ports.configurePasteboard(paths.localPasteboard, paths.isolatedPasteboard);
        cache = image.cache;
        loadDynamicRegion(paths);
        if (paths.init) ports.selfPid = 1;
        if (memory.supportsChildWait() && (paths.init || paths.systemChildren || !paths.spawnHelpers.empty())) {
            children = paths.systemChildren;
            if (!children) {
                auto limit = paths.bootProcessLimit ? paths.bootProcessLimit : system_process::Table::defaultProcessLimit;
                children = std::make_shared<system_process::Table>(system_process::Handle{}, limit);
            }
            if (!paths.init && !paths.systemChildren) application = &paths;
            processRoot = paths.sysroot;
            systemData = paths.systemData;
            processTrust = paths.bootTrust;
            childInstructions = paths.instructionLimit;
            childTimeout = paths.timeoutMs;
        }
        if (paths.systemPid) ports.selfPid = paths.systemPid;
        if (paths.notificationService) {
            // The host supervisor may assign an application PID in the
            // Hybrid namespace without taking the System Mode launch path.
            if (paths.init || paths.systemPid || paths.systemParent || paths.isolatedPasteboard || paths.trustServer)
                throw std::runtime_error("cannot combine notification grant with this launch profile");
            ports.selfPid = paths.notificationService->identity.pid;
        }
        sessionId = paths.init ? 0 : paths.systemParent ? paths.systemSession : 1;
        groupId = paths.init ? 0 : paths.systemParent ? paths.systemGroup : 1;
        membership = paths.membership;
        ports.setNameLimits(membership.portSoftLimit, paths.systemPortHardLimit ? 0 : membership.portHardLimit);
        ports.kernel = {image.allImages, bool(image.auth), ports.selfPid};
        if (paths.notificationService) {
            if (!ports.adoptNotificationService(*paths.notificationService))
                throw std::runtime_error("cannot attach inherited notification service");
            uniqueInfo.version = int32_t(ports.kernel.auditVersion);
        }
        if (paths.bootTrust && (paths.signing.flags & codesign::bootStatusPlatform)) {
            ports.enableIOKit();
            ports.kernel.trustedCodeHash = [trust = paths.bootTrust](Bytes bytes) {
                codesign::CdHash hash{};
                if (bytes.size() != hash.size()) return false;
                std::copy(bytes.begin(), bytes.end(), hash.begin());
                return trust->member(hash).has_value();
            };
        }
        if (paths.init || paths.systemParent) {
            if (!paths.applicationChild) {
                credentials = paths.credentials;
                foregroundApplication = paths.foregroundApplication;
                ports.kernel.uid = credentials->uid;
                ports.kernel.gid = credentials->gid;
                ports.kernel.auditVersion = paths.systemAuditVersion;
                uniqueInfo.version = int32_t(paths.systemAuditVersion);
                portHardLimit = paths.systemPortHardLimit;
                dirtyStatus = paths.systemDirtyStatus;
            }
            processSigning = paths.signing;
            ports.kernel.parentPid = paths.systemParent;
            threads[0].signalMask = paths.systemSignalMask;
            login = paths.systemLogin;
            if (paths.registeredMemory) ports.adoptRegisteredEntry(paths.registeredMemory);
            if (!paths.applicationChild) {
                ports.kernel.bootstrapPort = 0;
                if (paths.systemBootstrap)
                    ports.adoptChildBootstrap(*paths.systemBootstrap, paths.registeredBootstrap);
            }
        }
        // A system application holds framework resources while allocating
        // its own arenas. Real SwiftUI screens can exceed 256 MiB of mapped
        // firmware alone. Keep the independent per-image and per-request caps.
        if (image.viaDyld && cache) {
            ports.kernel.memorySize = 1ull << 30;
            cachePageLimit = dyldCachePages;
            if (!paths.init) ports.enableTrust(paths.systemTrust, paths.trustServer);
            if (!paths.init && !paths.systemPid && !paths.home.empty() && !paths.trustServer)
                ports.enableKeychain();
        }
        ports.setDisplay(paths.display, paths.bundleIdentifier, paths.present, paths.pollPointer, paths.pollInput,
                         paths.pickDocument, paths.visibility, paths.inputWaiting);
        for (auto address : {kCommpage, kCommpageRo}) {
            if (cache && cache->overlaps(address, kPage))
                throw std::runtime_error("shared cache overlaps commpage");
            auto data = idroid::commpage::page(address == kCommpage, ports.kernel.memorySize,
                                                bool(image.auth), memory.hasThreadPointer());
            if (address == kCommpage)
                sysctls.configure(data, bool(image.auth), children ? int32_t(children->limit()) : 1,
                                  paths.systemMode() ? &files : nullptr, paths.systemMode() ? children.get() : nullptr);
            reserve(address, kPage, 1, data, false);
        }
        for (auto s : image.segments) {
            if (cache && cache->overlaps(s.base, round_up(s.size)))
                throw std::runtime_error("image overlaps dyld shared region");
            auto maximum = (s.protection & 4) ? s.protection : (s.maximum & 3);
            reserve(s.base, round_up(s.size), s.protection, file.subspan(s.offset, s.bytes), false, maximum);
        }
        const uint64_t bottom = guest_hi() - image.stack;
        stackBottom = bottom;
        if (cache && cache->overlaps(bottom, image.stack)) throw std::runtime_error("stack overlaps cache");
        reserve(bottom, image.stack, 3, {}, false);
        sp = guest_hi();
        auto push = [&](const void* data, uint64_t n) {
            if (n > sp - bottom) throw std::runtime_error("arguments exceed guest stack");
            memory.write(sp -= n, data, n);
            return sp;
        };
        std::vector<uint64_t> pointers{image.header, args.size()};
        for (auto& arg : args) pointers.push_back(push(arg.c_str(), arg.size() + 1));
        pointers.push_back(0);
        if (!paths.home.empty()) {
            // Keep libc and Core Foundation on the same guest-only paths
            // as the container prepared by the launcher (ioswine tools/qrun).
            auto home = std::string(Mounts::data.substr(0, Mounts::data.size() - 1));
            for (const auto& entry : {"HOME=" + home, "CFFIXED_USER_HOME=" + home, "TMPDIR=" + home + "/tmp/"})
                pointers.push_back(push(entry.c_str(), entry.size() + 1));
        }
        if (files.hasRuntime()) {
            // ioswine's local keyboard path. The out-of-process keyboard
            // manager is absent in the per-application bootstrap namespace.
            constexpr char localKeyboard[] = "FEATUREFLAGS_DISABLED=UIKit/keyboard_oop";
            constexpr char uiPreferences[] = "FEATUREFLAGS_ENABLED=UIKit/UIPreferences";
            std::string library = "DYLD_INSERT_LIBRARIES=";
            for (auto name : paths.runtimeLibraries) {
                if (name == Mounts::uiLibrary) {
                    pointers.push_back(push(localKeyboard, sizeof localKeyboard));
                    pointers.push_back(push(uiPreferences, sizeof uiPreferences));
                }
                if (library.back() != '=') library += ':';
                library += Mounts::runtimeRoot;
                library += name;
            }
            pointers.push_back(push(library.c_str(), library.size() + 1));
            if (paths.interactive) {
                constexpr char interactive[] = "IUWP_INTERACTIVE=1";
                pointers.push_back(push(interactive, sizeof interactive));
            }
            if (image.trace) {
                constexpr char diagnostics[] = "IUWP_TRACE=1";
                pointers.push_back(push(diagnostics, sizeof diagnostics));
            }
        }
        for (const auto& entry : paths.environment)
            pointers.push_back(push(entry.c_str(), entry.size() + 1));
        pointers.push_back(0);
        auto appleIndex = pointers.size();
        if (image.viaDyld && !args.empty()) {
            auto path = "executable_path=" + (paths.systemPid ? paths.executableName : args.front());
            pointers.push_back(push(path.c_str(), path.size() + 1));
            if (paths.nanoAllocator) {
                constexpr char engage[] = "MallocNanoZone=1";
                pointers.push_back(push(engage, sizeof engage));
            }
            if (image.auth && !image.arm64e) {
                constexpr char policy[] = "ptrauth_disabled=1";
                pointers.push_back(push(policy, sizeof policy));
            }
            auto add = [&](const char* key, std::initializer_list<uint64_t> values) {
                std::string item(key);
                char separator = '=';
                for (auto value : values) {
                    char hex[24];
                    std::snprintf(hex, sizeof hex, "%c0x%llx", separator, (unsigned long long)value);
                    item += hex;
                    separator = ',';
                }
                pointers.push_back(push(item.c_str(), item.size() + 1));
            };
            auto addFile = [&](const char* key, const std::filesystem::path& filePath, const std::string& guest) {
                if (filePath.empty()) return;
                auto [dev, ino] = files.remember(filePath, guest);
                add(key, {dev, ino});
            };
            uint64_t entropy[4];
            if (!randomBytes(entropy, sizeof entropy)) throw std::runtime_error("cannot initialize guest entropy");
            add("main_stack", {guest_hi(), image.stack, bottom, 0});
            add("ptr_munge", {entropy[0]});
            add("stack_guard", {entropy[1] & ~uint64_t(255)});
            add("malloc_entropy", {entropy[2], entropy[3]});
            add("th_port", {ports.threadSelf()});
            addFile("executable_file", paths.executable, args.front());
            addFile("dyld_file", paths.interpreter, image.interpreter);
            if (auto hash = executableBootHash(file); !hash.empty())
                pointers.push_back(push(hash.c_str(), hash.size() + 1));
        }
        pointers.push_back(0);
        if (pointers.size() % 2) pointers.push_back(0);
        sp &= ~uint64_t(15);
        push(pointers.data(), pointers.size() * sizeof(uint64_t));
        argv = sp + 16;
        envp = argv + (args.size() + 1) * sizeof(uint64_t);
        apple = sp + appleIndex * sizeof(uint64_t);
    }

    Result invoke(uint64_t pc, int32_t number, const Args& args) {
        if (ports.trace) {
            using namespace idroid::gen;
            auto table = number < 0 ? std::span<const TrapName>(kMach) : std::span<const TrapName>(kBsd);
            auto index = number < 0 ? uint64_t(-int64_t(number)) : uint64_t(number);
            auto entry = index < table.size() ? table[index] : TrapName{};
            std::fprintf(stderr, "pc=%llx %s[%d]", (unsigned long long)pc,
                         entry.name ? entry.name : "trap", number);
            for (size_t i = 0; i < std::min<size_t>(args.size(), entry.nargs); ++i)
                std::fprintf(stderr, " %llx", (unsigned long long)args[i]);
        }
        const auto previousEntries = portHardLimit ? ports.ipcEntries(portHardLimit) : 0;
        auto result = syscall(number, args);
        if (ports.trace) {
            if (waiting()) std::fprintf(stderr, " -> waiting thread=%zu\n", current + 1);
            else std::fprintf(stderr, " -> %s%llx\n", result.error ? "errno " : "",
                              (unsigned long long)result.value);
        }
        checkPortHardLimit(previousEntries);
        return result;
    }

    Result syscall(int32_t number, Args a) {
        using namespace idroid::darwin;
        using namespace idroid::gen;
        using namespace idroid::commpage;
        if (auto fatal = criticalChildExit()) throw fatal->failure();
        ports.fireTimers();
        if (number == -3 || number == -4) return {absolute_time()};
        if (number == -M__kernelrpc_mach_vm_allocate_trap) return {machAllocate(a, false)};
        if (number == -M__kernelrpc_mach_vm_purgable_control_trap) return {purgeControl(a)};
        if (number == -M__kernelrpc_mach_vm_map_trap) return {machAllocate(a, true)};
        if (number == -M__kernelrpc_mach_vm_deallocate_trap) return {machChange(a, true)};
        if (number == -M__kernelrpc_mach_vm_protect_trap) return {machChange(a, false)};
        if (number == -M_mach_timebase_info_trap) {
            uint32_t ratio[] = {kTimebaseNumer, kTimebaseDenom};
            return {copyOut(a[0], ratio, sizeof ratio) ? 0u : 1u};
        }
        if (number == INT32_MIN) {
            if (!memory.hasThreadPointer()) return {ENOSYS_, true};
            switch (uint32_t(a[3])) {
            case 2:
                memory.threadPointer(a[0]);
                threads[current].tsd = a[0];
                return {a[0]};
            case 3: return {threads[current].tsd};
            default: return {ENOSYS_, true};
            }
        }
        if (number < 0) return {ports.trap(*this, -int64_t(number), a)};
        if (!number) {
            number = int32_t(a.front());
            std::shift_left(a.begin(), a.end(), 1);
            a.back() = 0;
        }
        switch (number) {
        case B_abort_with_payload: {
            using system_process::ExitReason;
            auto flags = (a[5] & ExitReason::userFlags) | ExitReason::fromUser | ExitReason::abort;
            if (!(flags & ExitReason::noCrashReport)) flags |= ExitReason::generateCrashReport;
            std::string reason;
            bool hasDescription = a[4] != 0;
            for (uint64_t i = 0; a[4] && i < ExitReason::descriptionLimit; ++i) {
                char ch;
                if (!copyIn(a[4] + i, &ch, 1)) {
                    flags |= ExitReason::failedCopy;
                    hasDescription = false;
                    reason.clear();
                    break;
                }
                if (!ch) break;
                reason.push_back(ch);
            }
            if (reason.size() == ExitReason::descriptionLimit) reason.resize(ExitReason::descriptionLimit - 1);
            std::string printable = reason;
            for (auto& ch : printable) if (static_cast<unsigned char>(ch) < 32) ch = ' ';
            const auto reasonNamespace = uint32_t(a[0]);
            auto message = "guest abort (namespace " + std::to_string(reasonNamespace) +
                ", code " + std::to_string(a[1]) + ") " + printable;
            constexpr auto signal = system_process::GuestSignal::abort;
            if (!(threads[current].signalMask & (1u << (uint32_t(signal) - 1)))) {
                // An abort reason is fatal even with NO_CRASH_REPORT.
                // OS_REASON_SIGNAL uses the reason code for crash policy.
                constexpr uint32_t osReasonSignal = 2; // XNU bsd/sys/reason.h.
                const auto crash = reasonNamespace != osReasonSignal || system_process::isCrashingSignal(uint32_t(a[1]));
                auto requested = uint32_t(a[3]);
                auto size = a[2] ? std::min(requested, ExitReason::payloadLimit) : 0u;
                std::array<uint8_t, ExitReason::payloadLimit> payload;
                if (a[2] && !requested) flags |= ExitReason::badParameters;
                if (a[2] && requested > ExitReason::payloadLimit) flags |= ExitReason::truncatedPayload;
                if (size && !copyIn(a[2], payload.data(), size)) {
                    flags |= ExitReason::failedCopy;
                    hasDescription = false;
                    size = 0;
                }
                ExitReason report{{reasonNamespace, a[1], flags, 0}, {}};
                std::string_view description(reason.c_str(), hasDescription ? reason.size() + 1 : 0);
                report.encode(description, Bytes(payload).first(size));
                throw system_process::SignaledExit(signal, crash, message, std::move(report));
            }
            throw std::runtime_error(message);
        }
        case B_csops: case B_csops_audittoken: {
            if (!processSigning) return {ENOSYS_, true};
            using system_process::SigningQuery;
            const auto query = static_cast<SigningQuery>(uint32_t(a[1]));
            const bool audited = number == B_csops_audittoken;
            const auto requestedPid = uint32_t(a[0]);
            const auto pid = requestedPid ? requestedPid : ports.selfPid;
            const bool traceAudit = audited && ports.trace;
            auto auditFailure = [&](Result result, const char* reason) {
                if (traceAudit) std::fprintf(stderr, " audit-reject=%s", reason);
                return result;
            };
            if (audited) {
                if (traceAudit) std::fprintf(stderr, " audit-caller=%u caller-version=%u caller-parent=%u target-pid=%u",
                    ports.selfPid, ports.kernel.auditVersion, ports.kernel.parentPid, pid);
                if (!ports.kernel.auditVersion) return auditFailure({ENOSYS_, true}, "outside-system-mode");
                if (!(processSigning->flags & codesign::bootStatusPlatform))
                    return auditFailure({EPERM_, true}, "untrusted-caller");
                if (!a[4]) return auditFailure({EINVAL_, true}, "null-token");
                if (query != SigningQuery::status && query != SigningQuery::identifier &&
                    query != SigningQuery::derEntitlements) return auditFailure({ENOTSUP_, true}, "operation");
            }
            if (query == SigningQuery::derEntitlements && !credentials) return {ENOTSUP_, true};
            system_process::QueryIdentity signing;
            if (pid != ports.selfPid) {
                if (!children) return auditFailure({ESRCH_, true}, "no-child-table");
                auto result = children->signing(pid, signing, query, audited);
                if (result.error) {
                    if (!traceAudit) return result;
                    return auditFailure(result, result.value != ESRCH_ ? "identity-snapshot" :
                        children->has(pid) ? "child-exited" : "target-outside-scope");
                }
            } else {
                signing = system_process::QueryIdentity::from(*processSigning, query, ports.kernel.auditVersion);
            }
            if (audited) {
                std::array<uint32_t, 8> token;
                if (!copyIn(a[4], token.data(), sizeof token)) return auditFailure({EFAULT_, true}, "unreadable-token");
                if (traceAudit) std::fprintf(stderr, " token-pid=%u token-version=%u target-version=%u",
                    token[5], token[7], signing.auditVersion);
                // As in XNU, these two fields are a lookup key. The supplied
                // token never determines the caller's rights or the target's metadata.
                if (!signing.auditVersion || token[5] != pid || token[7] != signing.auditVersion)
                    return auditFailure({ESRCH_, true}, "target-identity");
                if (!(signing.flags & codesign::bootStatusPlatform))
                    return auditFailure({EPERM_, true}, "untrusted-target");
                if (ports.trace) std::fprintf(stderr, " audit-pid=%u audit-version=%u", pid, signing.auditVersion);
            }
            if (query == SigningQuery::status) {
                if (a[3] < sizeof signing.flags) return {EINVAL_, true};
                if (ports.trace) std::fprintf(stderr, " flags=%x", signing.flags);
                return copyOut(a[2], &signing.flags, sizeof signing.flags) ? Result{0} : Result{EFAULT_, true};
            }
            if (query == SigningQuery::derEntitlements) {
                if (signing.derEntitlementsError) return {signing.derEntitlementsError, true};
                const auto& blob = signing.derEntitlements;
                // XNU returns without copying if the image has no DER and there are no
                // transmuted AMFI entitlements. A short buffer can request the actual size.
                if (blob.empty()) return {0};
                const uint32_t sizeHeader[] = {0, _byteswap_ulong(uint32_t(blob.size()))};
                if (a[3] < sizeof sizeHeader) return {ERANGE_, true};
                if (a[3] < blob.size())
                    return copyOut(a[2], sizeHeader, sizeof sizeHeader) ? Result{ERANGE_, true} : Result{EFAULT_, true};
                if (!copyOut(a[2], blob.data(), blob.size())) return {EFAULT_, true};
                if (ports.trace) std::fprintf(stderr, " der-entitlements-bytes=%zu", blob.size());
                return {0};
            }
            if (query != SigningQuery::identifier) return {ENOTSUP_, true};
            if (!signing.identifierBytes) return {ENOENT_, true};
            const auto length = signing.identifierBytes + 9;
            const uint32_t header[] = {0, _byteswap_ulong(length)};
            if (a[3] < sizeof header) return {ERANGE_, true};
            if (!copyOut(a[2], header, sizeof header)) return {EFAULT_, true};
            if (a[3] < length || signing.identifier.size() != signing.identifierBytes) return {ERANGE_, true};
            return copyOut(a[2] + sizeof header, signing.identifier.c_str(), signing.identifier.size() + 1)
                ? Result{0} : Result{EFAULT_, true};
        }
        case B_execve: return execve(a);
        case B_posix_spawn: return spawn(a);
        case B_kill: case B_pid_resume: return signalChild(a, number == B_pid_resume);
        case B_wait4: case B_wait4_nocancel:
            if (auto result = waitChild(a)) return *result;
            threads[current].childWait = a;
            return {0};
        case B_exit:
            exited = true;
            status = int(a[0] & 255);
            return {0};
        case B_pipe: case B_pipe2: case B_kqueue: case B_kevent: case B_kevent64:
        case B_necp_open: case B_necp_client_action:
        case B_socket: case B_connect: case B_connect_nocancel: case B_connectx:
        case B_socketpair: case B_select: case B_select_nocancel: case B_ioctl:
        case B_getsockname: case B_getpeername: case B_getsockopt: case B_setsockopt:
        case B_poll: case B_poll_nocancel: case B_shutdown:
        case B_recvfrom: case B_recvfrom_nocancel: case B_sendto: case B_sendto_nocancel:
        case B_recvmsg: case B_recvmsg_nocancel: case B_sendmsg: case B_sendmsg_nocancel:
            return network.syscall(*this, number, a);
        case B_open: case B_open_nocancel: return openFile(a[0], uint32_t(a[1]));
        case B_chdir: {
            auto fd = openFile(a[0], O_DIRECTORY_, true);
            if (fd.error) return fd;
            auto result = files.changeDirectory(fd.value);
            files.close(fd.value);
            return result;
        }
        case B_fchdir: return files.changeDirectory(a[0]);
        case B_guarded_open_np: {
            // XNU guarded_open_np requires GUARD_DUP and immutable O_CLOEXEC.
            auto guardFlags = uint32_t(a[2]), flags = uint32_t(a[3]);
            if (!(flags & O_CLOEXEC_) || !(guardFlags & 2) || (guardFlags & ~31u)) return {EINVAL_, true};
            uint64_t guard;
            if (!copyIn(a[1], &guard, sizeof guard)) return {EFAULT_, true};
            if (!guard) return {EINVAL_, true};
            auto fd = openFile(a[0], flags | O_CLOFORK_);
            if (!fd.error) files.setGuard(fd.value, guard, guardFlags);
            return fd;
        }
        case B_coalition_info: case B_coalition_ledger: {
            if (ports.selfPid != 1 || ports.kernel.uid) return {EPERM_, true};
            if (number == B_coalition_info ? a[0] != 2 : a[0] != 1) return {ENOTSUP_, true};
            uint64_t id, length;
            if (!copyIn(a[1], &id, sizeof id) || !copyIn(a[3], &length, sizeof length)) return {EFAULT_, true};
            auto it = coalitions.find(id);
            if (it == coalitions.end()) return {ESRCH_, true};
            if (number == B_coalition_info) {
                if (!(it->second.flags & 0xf0)) return {EINVAL_, true};
                decltype(it->second.name) name{};
                if (!copyIn(a[2], name.data(), std::min<uint64_t>(length, name.size() - 1))) return {EFAULT_, true};
                it->second.name = name;
                return {0};
            }
            if (it->second.flags & 0xf0) return {EINVAL_, true};
            int64_t limit = 0;
            if (!copyIn(a[2], &limit, std::min<uint64_t>(length, sizeof limit))) return {EFAULT_, true};
            if (!limit || limit < -1 || limit > (1ll << 24)) return {EINVAL_, true};
            it->second.logicalWriteLimit = limit;
            if (ports.trace) std::fprintf(stderr, " logical-writes-limit=%lld", (long long)limit);
            return {0};
        }
        case B_coalition: {
            // XNU mach/coalition.h, sys_coalition.c. Only init owns the
            // resource and jetsam groups in this boot session.
            if (ports.selfPid != 1 || ports.kernel.uid) return {EPERM_, true};
            const auto op = uint32_t(a[0]), flags = uint32_t(a[2]);
            if (op == 1) {
                if ((flags & ~0xff3u) || ((flags >> 4) & 15) > 1 || (flags >> 8) > 4)
                    return {EINVAL_, true};
                if (coalitions.size() >= 4096) return {ENOMEM_, true};
                if (!copyOut(a[1], &nextCoalition, sizeof nextCoalition)) return {EFAULT_, true};
                coalitions.emplace(nextCoalition++, Coalition{flags});
                return {0};
            }
            if ((op != 2 && op != 3) || flags) return {EINVAL_, true};
            uint64_t id;
            if (!copyIn(a[1], &id, sizeof id)) return {EFAULT_, true};
            auto it = coalitions.find(id);
            if (it == coalitions.end()) return {ESRCH_, true};
            if (op == 2) {
                if (it->second.terminated) return {EALREADY_, true};
                it->second.terminated = true;
            } else {
                if (!it->second.terminated || (children && children->liveMember(id))) return {EBUSY_, true};
                coalitions.erase(it);
            }
            return {0};
        }
        case B_memorystatus_control: return memoryStatusControl(a);
        case B_access: return accessFile(a[0], uint32_t(a[1]));
        case B_chmod: case B_fchmod: return changeMode(a[0], uint32_t(a[1]), number == B_chmod);
        case B_utimes: return changeTimes(a[0], a[1]);
        case B_faccessat:
            if (a[3] & ~uint64_t(AT_EACCESS_ | AT_SYMLINK_NOFOLLOW_)) return {EINVAL_, true};
            return accessFile(a[1], uint32_t(a[2]), int32_t(a[0]));
        case B_openat: case B_openat_nocancel: return openFile(a[1], uint32_t(a[2]), false, int32_t(a[0]));
        case B_mkdir: return changePath(Files::Change::mkdir, a[0]);
        case B_mkdirat: return changePath(Files::Change::mkdir, a[1], int32_t(a[0]));
        case B_unlink: return changePath(Files::Change::unlink, a[0]);
        case B_rmdir: return changePath(Files::Change::rmdir, a[0]);
        case B_unlinkat:
            if (uint32_t(a[2]) & ~AT_REMOVEDIR_) return {EINVAL_, true};
            return changePath((a[2] & AT_REMOVEDIR_) ? Files::Change::rmdir : Files::Change::unlink,
                              a[1], int32_t(a[0]));
        case B_rename: return renamePath(AT_FDCWD_, a[0], AT_FDCWD_, a[1]);
        case B_renameat: case B_renameatx_np:
            return renamePath(int32_t(a[0]), a[1], int32_t(a[2]), a[3], number == B_renameatx_np ? uint32_t(a[4]) : 0);
        case B_fstatat64: return statFile(a[1], a[2], true, int32_t(a[0]));
        case B_fsctl: case B_ffsctl: {
            // iOS 27 libSystem queries APFS device status with _IOR('J', 106, uint64_t).
            // A directory-backed system root has no underlying APFS device flags.
            constexpr uint32_t deviceStatus = 0x40084a6a;
            if (uint32_t(a[1]) != deviceStatus || a[3]) return {ENOTSUP_, true};
            auto fd = number == B_fsctl ? openFile(a[0], 0, true) : Result{a[0]};
            if (fd.error) return fd;
            VolumeInfo info{};
            auto status = files.volume(fd.value, ports.kernel.uid, info);
            if (number == B_fsctl) files.close(fd.value);
            if (status.error) return status;
            if (std::string_view(info.f_mntonname) != "/") return {ENOTSUP_, true};
            uint64_t flags = 0;
            return copyOut(a[2], &flags, sizeof flags) ? Result{0} : Result{EFAULT_, true};
        }
        case B_getfsstat64: {
            if (!processSigning) return {ENOSYS_, true};
            if (a[2] > 2) return {EINVAL_, true};
            const std::array<std::string_view, 2> names{"/", Mounts::systemDataRoot};
            size_t count = files.hasSystemData() ? names.size() : 1;
            if (!a[0]) return {count};
            if (int32_t(a[1]) < 0) return {EINVAL_, true};
            count = std::min(count, uint32_t(a[1]) / sizeof(VolumeInfo));
            for (size_t i = 0; i < count; ++i) {
                auto fd = files.open(names[i], O_DIRECTORY_, true);
                if (fd.error) return fd;
                VolumeInfo info{};
                auto status = files.volume(fd.value, ports.kernel.uid, info);
                files.close(fd.value);
                if (status.error) return status;
                if (!copyOut(a[0] + i * sizeof info, &info, sizeof info)) return {EFAULT_, true};
            }
            return {count};
        }
        case B_statfs64: case B_fstatfs64: {
            auto fd = number == B_statfs64 ? openFile(a[0], 0, true) : Result{a[0]};
            if (fd.error) return fd;
            VolumeInfo info{};
            auto status = files.volume(fd.value, ports.kernel.uid, info);
            if (number == B_statfs64) files.close(fd.value);
            if (status.error) return status;
            return copyOut(a[1], &info, sizeof info) ? Result{0} : Result{EFAULT_, true};
        }
        case B_getdirentries64: {
            if (a[2] > maxMapped) return {EINVAL_, true};
            uint64_t base = 0;
            if (!accessible(a[1], a[2], 2) || (a[3] && !accessible(a[3], sizeof base, 2)))
                return {EFAULT_, true};
            std::vector<uint8_t> data(a[2]);
            auto result = files.entries(a[0], data, base);
            if (result.error) return result;
            auto tail = Files::directoryFlagsSize(data.size());
            if (result.value) memory.write(a[1], data.data(), result.value);
            if (tail) memory.write(a[1] + data.size() - tail, data.data() + data.size() - tail, tail);
            if (a[3]) memory.write(a[3], &base, sizeof base);
            return result;
        }
        case B_fcntl: case B_fcntl_nocancel: {
            if (a[1] == 59 || a[1] == 97 || a[1] == 98) return validateLibrary(a[0], uint32_t(a[1]), a[2]);
            auto command = uint32_t(a[1]);
            if (auto length = FileLocks::size(command)) {
                if (!files.contains(a[0])) return {EBADF_, true};
                FileLock request{};
                if (!copyIn(a[2], &request, length)) return {EFAULT_, true};
                auto result = files.lock(a[0], command, request);
                if (!result.error && (command == 7 || command == 92) && !copyOut(a[2], &request, length))
                    return {EFAULT_, true};
                return result;
            }
            std::string path;
            auto result = files.control(a[0], uint32_t(a[1]), a[2], path);
            if (!path.empty() && !copyOut(a[2], path.c_str(), path.size() + 1)) return {EFAULT_, true};
            return result;
        }
        case B_read: case B_read_nocancel: return transfer(a[0], a[1], a[2], false);
        case B_readv: case B_readv_nocancel: return transferVector(a[0], a[1], int32_t(a[2]), false);
        case B_pread: case B_pread_nocancel: return transfer(a[0], a[1], a[2], false, &a[3]);
        case B_pwrite: case B_pwrite_nocancel: return transfer(a[0], a[1], a[2], true, &a[3]);
        case B_fsync: case B_fsync_nocancel: return files.sync(a[0]);
        case B_shm_open: case B_shm_unlink: {
            if (!children || !credentials || !files.systemMode()) return {ENOSYS_, true};
            std::string name;
            auto result = copyPath(a[0], name, sizeof(BootMemory::Object::name));
            if (result.error) return result;
            return files.sharedObject(children->sharedMemory(), name, number == B_shm_unlink,
                                      uint32_t(a[1]), uint32_t(a[2]), *credentials);
        }
        case B_ftruncate: {
            auto result = files.truncate(a[0], a[1]);
            if (!result.error) vnodes.fileChanged(files, a[0], VnodeWatch::attributed);
            return result;
        }
        case B_stat64: case B_lstat64: return statFile(a[0], a[1], true);
        case B_getattrlist: return pathAttributes(a[0], a[1], a[2], a[3], a[4]);
        case B_getattrlistbulk: return pathAttributes(a[0], a[1], a[2], a[3], a[4], true);
        case B_fstat64: return statFile(a[0], a[1], false);
        case B_flistxattr: {
            // XNU forbids NOFOLLOW, NOSECURITY, NODEFAULT, NOFOLLOW_ANY and RESOLVE_BENEATH on fd calls.
            constexpr uint32_t invalidOptions = 0x01 | 0x08 | 0x10 | 0x40 | 0x80;
            if (uint32_t(a[3]) & invalidOptions) return {EINVAL_, true};
            return files.listExtendedAttributes(a[0]);
        }
        case B_stat64_extended: case B_lstat64_extended: case B_fstat64_extended: {
            auto result = statFile(a[0], a[1], number != B_fstat64_extended);
            // XNU reports zero bytes if the vnode has no Darwin filesec.
            // The guest mount provides Unix metadata and no Darwin ACL payload.
            const uint64_t securitySize = 0;
            if (!result.error && a[2] && !copyOut(a[3], &securitySize, sizeof securitySize))
                return {EFAULT_, true};
            return result;
        }
        case B_write: case B_write_nocancel: return transfer(a[0], a[1], a[2], true);
        case B_writev: case B_writev_nocancel: return transferVector(a[0], a[1], int32_t(a[2]), true);
        case B_guarded_write_np: case B_guarded_pwrite_np: {
            uint64_t guard;
            if (!copyIn(a[1], &guard, sizeof guard)) return {EFAULT_, true};
            return transfer(a[0], a[2], a[3], true, number == B_guarded_pwrite_np ? &a[4] : nullptr, &guard);
        }
        case B_dup: return files.duplicate(int(a[0]));
        case B_dup2: {
            auto target = uint32_t(a[1]);
            auto result = files.duplicate(int(a[0]), target);
            if (!result.error && target != uint32_t(a[0])) work.closeDescriptor(target);
            return result;
        }
        case B_change_fdguard_np: {
            // XNU kern_guarded.c. fdflagsp is an in/out pointer. Return the
            // previous close flags before switching guard ownership.
            uint64_t old, next;
            uint32_t flags = 0;
            if ((a[1] && !copyIn(a[1], &old, sizeof old)) ||
                (a[3] && !copyIn(a[3], &next, sizeof next)) ||
                (a[5] && !copyIn(a[5], &flags, sizeof flags))) return {EFAULT_, true};
            if (!files.contains(a[0])) return {EBADF_, true};
            auto previous = files.descriptorFlags(a[0]);
            if (a[5] && !copyOut(a[5], &previous, sizeof previous)) return {EFAULT_, true};
            return files.changeGuard(a[0], a[1] ? &old : nullptr, a[2], a[3] ? &next : nullptr, a[4], flags);
        }
        case B_close: case B_close_nocancel: case B_guarded_close_np: {
            uint64_t guard;
            bool guarded = number == B_guarded_close_np;
            if (guarded && !copyIn(a[1], &guard, sizeof guard)) return {EFAULT_, true};
            auto valid = files.checkGuard(a[0], false, guarded ? &guard : nullptr);
            if (valid.error) return valid;
            work.closeDescriptor(a[0]);
            return files.close(a[0], true);
        }
        case B_lseek: return files.seek(a[0], int64_t(a[1]), a[2]);
        case B_getpid: return {ports.selfPid};
        case B_getppid: return {ports.kernel.parentPid};
        case B_setsid:
            if (groupId == ports.selfPid) return {EPERM_, true};
            sessionId = groupId = ports.selfPid;
            return {sessionId};
        case B_getpgrp: return {groupId};
        case B_iopolicysys: {
            struct Policy { int32_t scope, type, value; } p{};
            constexpr int get = 1, set = 2, processScope = 0, lowSpaceWrites = 9;
            if (!copyIn(a[1], &p, sizeof p)) return {EFAULT_, true};
            if (ports.trace) std::fprintf(stderr, " io-policy=%d/%d/%d", p.type, p.scope, p.value);
            if (p.type != lowSpaceWrites) return {ENOTSUP_, true};
            if (p.scope != processScope) return {EINVAL_, true};
            if (a[0] == get) {
                p.value = allowLowSpaceWrites;
                return copyOut(a[1], &p, sizeof p) ? Result{0} : Result{EFAULT_, true};
            }
            if (a[0] != set || (p.value != 0 && p.value != 1)) return {EINVAL_, true};
            if (!processSigning || !processSigning->lowSpaceWritesEntitled) return {EPERM_, true};
            // No guest-reserved blocks on this volume. Windows disk-full
            // errors still propagate to the caller for both policy states.
            allowLowSpaceWrites = p.value != 0;
            return {0};
        }
        case B_setlogin: {
            if (ports.kernel.uid) return {EPERM_, true};
            Mounts::Login next{};
            for (size_t i = 0; i < next.size(); ++i) {
                if (!copyIn(a[0] + i, &next[i], 1)) return {EFAULT_, true};
                if (!next[i]) {
                    login = next;
                    return {0};
                }
            }
            return {EINVAL_, true};
        }
        case B_getlogin:
            return copyOut(a[0], login.data(), std::min<uint64_t>(a[1], login.size()))
                ? Result{0} : Result{EFAULT_, true};
        case B_getsid: case B_getpgid:
            if (uint32_t(a[0]) && uint32_t(a[0]) != ports.selfPid) return {ESRCH_, true};
            return {number == B_getsid ? sessionId : groupId};
        case B_getpriority: {
            if (a[0] != spawn_abi::darwinRole || !credentials) return {ENOSYS_, true};
            auto pid = uint32_t(a[1]);
            if (!pid || pid == ports.selfPid) return {foregroundApplication ? spawn_abi::uiFocal : 0u};
            if (ports.kernel.uid) return {EPERM_, true};
            return children ? children->darwinRole(pid) : Result{ESRCH_, true};
        }
        case B_getuid: case B_geteuid: return {ports.kernel.uid};
        case B_getgid: case B_getegid: return {ports.kernel.gid};
        case B_getgroups: {
            if (!credentials) return {ENOSYS_, true};
            auto capacity = int32_t(a[0]);
            if (!capacity) return {credentials->groupCount};
            if (capacity < int32_t(credentials->groupCount)) return {EINVAL_, true};
            return copyOut(a[1], credentials->groups.data(), credentials->groupCount * sizeof(uint32_t))
                ? Result{credentials->groupCount} : Result{EFAULT_, true};
        }
        case B_setuid: case B_seteuid: case B_setreuid: case B_setgid: case B_setegid:
        case B_setregid: case B_setgroups: case B_initgroups:
            return credentials && ports.kernel.uid ? Result{EPERM_, true} : Result{ENOSYS_, true};
        case B_proc_rlimit_control:
            if (int32_t(a[0]) != -1 && uint32_t(a[0]) != ports.selfPid) return {ESRCH_, true};
            // XNU kern_resource.c retired RLIMIT_WAKEUPS_MONITOR. No argument is read.
            if (uint32_t(a[1]) == 1) return {0};
            return {ENOTSUP_, true};
        case B_getrlimit: {
            // Darwin libc asks for the POSIX variant before opening a FILE.
            // As in iDroid, use the guest descriptor table's own ceiling.
            constexpr unsigned posix = 0x1000, stack = 3, nofile = 8;
            auto resource = uint32_t(a[0]) & ~posix;
            if (resource > nofile) return {EINVAL_, true};
            if (resource != nofile && resource != stack) return {ENOSYS_, true};
            // libpthread and JavaScriptCore need the main stack's actual mapped range.
            uint64_t limit = resource == stack ? guest_hi() - stackBottom : Files::descriptorLimit;
            uint64_t bounds[] = {limit, limit};
            return copyOut(a[1], bounds, sizeof bounds) ? Result{0} : Result{EFAULT_, true};
        }
        case B_gettid: return {ESRCH_, true}; // no identity assumed with settid
        case B___mac_syscall: return queryPolicy(a);
        case B_issetugid: return {0}; // no set-ID exec in this namespace
        case B_proc_info: {
            if (a[0] == 15) { // PROC_INFO_CALL_SET_DYLD_IMAGES
                if (uint32_t(a[1]) != ports.selfPid || !ports.kernel.setDyldInfo(a[4], uint32_t(a[5])))
                    return {EINVAL_, true};
                if (ports.trace) std::fprintf(stderr, " dyld-images-registered");
                return {0};
            }
            if (a[0] == 8) // PROC_INFO_CALL_DIRTYCONTROL
                return procDirtyControl(uint32_t(a[1]), uint32_t(a[2]), uint32_t(a[3]));
            if (a[0] == 5 && a[2] == 2) { // PROC_INFO_CALL_SETCONTROL / PROC_SELFSET_THREADNAME
                if (uint32_t(a[1]) != ports.selfPid) return {EINVAL_, true};
                // pthread_setname_np supplies a byte count without the trailing NUL.
                // As in XNU proc_setcontrol, only publish the new name after copyin.
                decltype(ThreadState::name) name{};
                auto size = uint32_t(a[5]);
                if (size >= name.size()) return {ENAMETOOLONG_, true};
                if (size && !copyIn(a[4], name.data(), size)) return {EFAULT_, true};
                threads[current].name = name;
                return {0};
            }
            if (a[0] != 2) return {ENOTSUP_, true}; // PROC_INFO_CALL_PIDINFO
            if (a[2] == 24 || a[2] == 25) // PROC_PIDEXITREASONINFO / PROC_PIDEXITREASONBASICINFO
                return procExitReason(uint32_t(a[1]), a[4], uint32_t(a[5]), a[2] == 25);
            if (a[2] == 13 && uint32_t(a[1]) != ports.selfPid) { // PROC_PIDT_SHORTBSDINFO
                if (a[5] < sizeof(ProcShortInfo)) return {ENOMEM_, true};
                const auto pid = uint32_t(a[1]);
                if (!children) return {ESRCH_, true};
                system_process::QueryIdentity identity;
                auto result = children->signing(pid, identity, system_process::SigningQuery::status);
                if (result.error) return result;
                if (!children->live(pid)) {
                    if (!a[3]) return {ESRCH_, true};
                    identity.info.status = 5; // SZOMB
                }
                const auto& info = identity.info;
                return copyOut(a[4], &info, sizeof info) ? Result{sizeof info} : Result{EFAULT_, true};
            }
            if (a[2] == 20) { // PROC_PIDCOALITIONINFO
                auto pid = uint32_t(a[1]);
                auto record = pid == ports.selfPid ? &membership : children ? children->membership(pid) : nullptr;
                if (!record) return {ESRCH_, true};
                std::array<uint64_t, 5> info{record->ids[0], record->ids[1]};
                if (a[5] < sizeof info) return {ENOMEM_, true};
                return copyOut(a[4], &info, sizeof info) ? Result{sizeof info} : Result{EFAULT_, true};
            }
            if (uint32_t(a[1]) != ports.selfPid) return {ESRCH_, true};
            if (a[2] == 3 || a[2] == 13 || a[2] == 18) // PROC_PIDT_*BSDINFO
                return procBsdInfo(uint32_t(a[2]), a[4], uint32_t(a[5]));
            if (a[2] == 17) { // PROC_PIDUNIQIDENTIFIERINFO
                if (a[5] < sizeof uniqueInfo) return {ENOMEM_, true};
                return copyOut(a[4], &uniqueInfo, sizeof uniqueInfo) ?
                    Result{sizeof uniqueInfo} : Result{EFAULT_, true};
            }
            if (a[2] == 11 && !executablePath.empty()) {
                if (a[5] <= executablePath.size()) return {ENOMEM_, true};
                return copyOut(a[4], executablePath.c_str(), executablePath.size() + 1) ?
                    Result{0} : Result{EFAULT_, true};
            }
            return {ENOTSUP_, true};
        }
        case B_bsdthread_register: return registerThread(a);
        case B_bsdthread_create: return createPthread(a);
        case B_bsdthread_terminate: return terminatePthread(a);
        case B___semwait_signal: case B___semwait_signal_nocancel: {
            // Reuse Mach's permit queue. Only the BSD caller sees errno on wake.
            if (!memory.supportsPthreads() || !a[0] || (a[2] && !a[3])) return {ENOTSUP_, true};
            if (a[2] && (a[4] > UINT32_MAX || a[5] >= 1000000000)) return {EINVAL_, true};
            if (a[1] && ports.trap(*this, M_semaphore_signal_trap, {a[1]})) return {EINVAL_, true};
            auto kr = ports.trap(*this, a[2] ? M_semaphore_timedwait_trap : M_semaphore_wait_trap,
                                 {a[0], a[4], a[5]});
            threads[current].bsdSemaphore = ports.blocking;
            return semaphoreResult(kr);
        }
        case B_sigprocmask: case B___pthread_sigmask: {
            auto& mask = threads[current].signalMask;
            uint32_t next = mask;
            if (a[1]) {
                uint32_t set;
                if (!copyIn(a[1], &set, sizeof set)) return {EFAULT_, true};
                if (a[0] == 1) next |= set;
                else if (a[0] == 2) next &= ~set;
                else if (a[0] == 3) next = set;
                else return {EINVAL_, true};
            }
            if (a[2] && !copyOut(a[2], &mask, sizeof mask)) return {EFAULT_, true};
            mask = next & ~((1u << 8) | (1u << 16)); // SIGKILL and SIGSTOP
            return {0};
        }
        case B_sigsuspend: case B_sigsuspend_nocancel:
            // No signal delivery source yet. Suspend only this thread and let
            // runnable workers, timers and the host execution deadline proceed.
            if (!memory.supportsPthreads()) return {ENOTSUP_, true};
            threads[current].signalWait = true;
            return {0};
        case B_psynch_mutexwait: case B_psynch_mutexdrop:
            if (!memory.hasThreadPointer()) return {ENOSYS_, true};
            return locks.mutex(current, number == B_psynch_mutexdrop, a);
        case B_psynch_cvwait: case B_psynch_cvsignal:
        case B_psynch_cvbroad: case B_psynch_cvclrprepost:
            if (!memory.hasThreadPointer()) return {ENOSYS_, true};
            return locks.condition(*this, number, a);
        case B_ulock_wait: case B_ulock_wait2: case B_ulock_wake:
            if (!memory.hasThreadPointer()) return {ENOSYS_, true};
            return locks.syscall(*this, number, a);
        case B_kqueue_workloop_ctl:
        case B_workq_open: case B_workq_kernreturn: case B_kevent_qos: case B_kevent_id:
            if (!memory.hasThreadPointer()) return {ENOSYS_, true};
            if (!thread.size) return {EINVAL_, true};
            return work.syscall(*this, number, a, current);
        case B_work_interval_ctl: return workInterval(a);
        case B_bsdthread_ctl:
            if (!thread.size) return {EINVAL_, true};
            switch (a[0]) {
            case 0x20: // GET_QOS
                if (!ports.isSelfThread(a[1])) return {EINVAL_, true};
                return {threads[current].qos};
            case 0x100: // SET_SELF, QoS only
                if (a[3] & ~uint64_t(1)) return {ENOTSUP_, true};
                if (a[3] & 1) threads[current].qos = uint32_t(a[1]);
                return {0};
            case 0x800: return {1}; // virtual CPU count for the requested QoS
            default: return {ENOTSUP_, true};
            }
        case B_sysctl: case B_sysctlbyname: return sysctls.query(*this, a, number == B_sysctlbyname);
        case B_getentropy: {
            std::array<uint8_t, 256> bytes;
            if (a[1] > bytes.size()) return {EINVAL_, true};
            if (!a[1]) return {0};
            if (!randomBytes(bytes.data(), ULONG(a[1]))) return {EIO_, true};
            return copyOut(a[0], bytes.data(), a[1]) ? Result{0} : Result{EFAULT_, true};
        }
        case B_thread_selfid: return {threads[current].identifier ? threads[current].identifier : current + 1};
        case B_gettimeofday: {
            auto us = wallMicros();
            auto ticks = absolute_time();
            uint64_t tv[] = {us / 1000000, us % 1000000};
            if ((a[0] && !copyOut(a[0], tv, sizeof tv)) ||
                (a[2] && !copyOut(a[2], &ticks, sizeof ticks))) return {EFAULT_, true};
            return {0};
        }
        case B_fsgetpath: case B_fsgetpath_ext: {
            uint32_t fsid[2];
            if (!copyIn(a[2], fsid, sizeof fsid)) return {EFAULT_, true};
            auto path = files.pathFor(fsid[0], a[3]);
            if (!path) return {ENOENT_, true};
            auto length = path->size() + 1;
            if (length > a[1]) return {ENOSPC_, true};
            return copyOut(a[0], path->c_str(), length) ? Result{length} : Result{EFAULT_, true};
        }
        case B_shared_region_check_np: {
            if (a[0] == UINT64_MAX) return {0};
            if (!cache) return {ENOMEM_, true};
            uint64_t base = cache->base();
            return copyOut(a[0], &base, sizeof base) ? Result{0} : Result{EFAULT_, true};
        }
        case B_munmap: return change(a[0], a[1], 0, true);
        case B_mprotect: return change(a[0], a[1], a[2], false);
        case B_madvise: return advise(a[0], a[1], int(a[2]));
        case B_mmap: return allocate(a);
        default: return {ENOSYS_, true};
        }
    }
};
} // namespace iuwp
