// A boot session creates only translated ARM64 children from its mounted root.
#pragma once

#include "spawn_abi.hpp"
#include "link.hpp"
#include "boot_signing.hpp"
#include "session_ipc.hpp"
#include <atomic>
#include <chrono>
#include <type_traits>

namespace iuwp::system_process {
struct CloseHandleOnExit {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleOnExit>;
struct UnmapOnExit {
    void operator()(const void* view) const { UnmapViewOfFile(view); }
};
using View = std::unique_ptr<const void, UnmapOnExit>;

struct Startup {
    uint32_t processLimit = 0;
    Display display{};
    Mounts::Credentials credentials{};
    Mounts::Login login{};
    Mounts::Membership membership{};
    uint32_t registeredBootstrap = 0, nanoAllocator = 0;
    uint32_t pid, parent, group, session;
    uint32_t arguments, environment, textBytes, timeout, descriptorCount, signalMask;
    uint32_t bootstrapName = 0, trustBytes = 0;
    BootPeer parentPeer{};
    uint32_t secondaryBootstrap = 0;
    uint32_t applicationChild = 0, networkMode = 0;
    uint64_t pidMapping = 0, identityMapping = 0;
    uint64_t entryMapping = 0;
    uint32_t entryLength = 0, entryProtection = 0;
    uint64_t instructions, bootstrapInput = 0, bootstrapOutput = 0, executable = 0, trustMapping = 0;
};
inline constexpr size_t maxText = 128 * 1024, maxStrings = 1024;
inline constexpr auto childIdentity = UINT32_MAX;
inline constexpr auto maxStartup = sizeof(Startup) + maxBootDescriptors * sizeof(BootDescriptor) + maxText;

inline Result executable(const std::filesystem::path& root, std::string_view guest,
                         std::filesystem::path& target) {
    using namespace idroid::darwin;
    if (guest.empty() || guest.front() != '/') return {EINVAL_, true};
    std::wstring extended;
    if (auto error = Mounts::resolve(root, guest.substr(1), extended)) return {error, true};
    auto relative = guest.substr(1);
    auto utf8 = std::u8string_view(reinterpret_cast<const char8_t*>(relative.data()), relative.size());
    target = root / std::filesystem::path(utf8);
    return {0};
}

inline Result applicationExecutable(const std::filesystem::path& bundle, std::string_view guest,
                                    std::filesystem::path& target) {
    if (!guest.starts_with(Mounts::app)) return {idroid::darwin::EACCES_, true};
    return executable(bundle, guest.substr(Mounts::app.size() - 1), target);
}

inline bool matchesInstalledImage(Bytes image, std::string_view sha256) {
    std::array<uint8_t, 32> digest{};
    if (sha256.size() != digest.size() * 2 || BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
        const_cast<PUCHAR>(image.data()), ULONG(image.size()), digest.data(), ULONG(digest.size())) < 0) return false;
    constexpr std::string_view hex = "0123456789abcdef";
    for (size_t i = 0; i < digest.size(); ++i)
        if (sha256[i * 2] != hex[digest[i] >> 4] || sha256[i * 2 + 1] != hex[digest[i] & 15]) return false;
    return true;
}

inline Handle duplicate(HANDLE original) {
    HANDLE copy = nullptr;
    if (!original || original == INVALID_HANDLE_VALUE ||
        !DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &copy, 0,
                         TRUE, DUPLICATE_SAME_ACCESS)) return {};
    return Handle(copy);
}

struct ShortInfo {
    uint32_t pid, parent, group, status;
    char name[16]{};
    uint32_t flags, uid, gid, realUid, realGid, savedUid, savedGid, reserved;

    static ShortInfo make(uint32_t pid, uint32_t parent, uint32_t group, std::string_view path,
                          uint32_t uid, uint32_t gid, uint32_t realGid) {
        ShortInfo info{pid, parent, group, 2, {}, 0x10, uid, gid, uid, realGid, uid, realGid, 0};
        path.remove_prefix(path.rfind('/') + 1);
        path.copy(info.name, sizeof info.name - 1);
        return info;
    }
};
static_assert(sizeof(ShortInfo) == 64);

struct QueryIdentity {
    uint32_t flags = 0, identifierBytes = 0;
    std::string identifier;
    ShortInfo info{};
};

// Private host metadata for csops. The parent maps this section read-only.
// The worker builds the next slot before publishing its generation. If the
// worker exits mid-update, the last committed slot remains readable.
struct IdentityUpdates {
    static constexpr size_t maxIdentifier = 32 * 1024;

    struct Slot {
        std::array<char, sizeof(ShortInfo)> info;
        uint32_t flags, length;
        std::array<char, maxIdentifier> identifier;
    };
    uint64_t generation;
    uint32_t dirtyStatus;
    std::array<Slot, 2> slots;

    static_assert(std::atomic_ref<uint64_t>::is_always_lock_free &&
                  std::atomic_ref<uint32_t>::is_always_lock_free &&
                  std::atomic_ref<char>::is_always_lock_free);

    void publish(const Mounts::Signing& signing, const ShortInfo& info) {
        auto commit = std::atomic_ref(generation);
        const auto next = commit.load() + 1;
        auto& slot = slots[next % slots.size()];
        const auto size = signing.identifier.size();
        for (size_t i = 0; i < sizeof info; ++i)
            std::atomic_ref(slot.info[i]).store(reinterpret_cast<const char*>(&info)[i]);
        std::atomic_ref(slot.flags).store(signing.flags);
        std::atomic_ref(slot.length).store(uint32_t(size));
        if (size <= slot.identifier.size())
            for (size_t i = 0; i < size; ++i)
                std::atomic_ref(slot.identifier[i]).store(signing.identifier[i]);
        commit.store(next);
    }

    template<class T>
    static T load(const T& value) {
        // The bundled libc++ cannot load through atomic_ref<const T>.
        // This is a lock-free load from the parent's read-only view.
        return std::atomic_ref(const_cast<T&>(value)).load();
    }

    Result read(QueryIdentity& output, bool wantIdentifier) const {
        for (unsigned attempt = 0; attempt < 4; ++attempt) {
            const auto current = load(generation);
            if (!current) return {0}; // The parent still has the original signing identity.
            const auto& slot = slots[current % slots.size()];
            const auto flags = load(slot.flags);
            const auto size = load(slot.length);
            std::string identifier;
            if (wantIdentifier && size <= slot.identifier.size()) {
                identifier.resize(size);
                for (size_t i = 0; i < size; ++i)
                    identifier[i] = load(slot.identifier[i]);
            }
            ShortInfo info;
            for (size_t i = 0; i < sizeof info; ++i)
                reinterpret_cast<char*>(&info)[i] = load(slot.info[i]);
            if (load(generation) == current) {
                output = {flags, size, std::move(identifier), info};
                return {1};
            }
        }
        return {idroid::darwin::EAGAIN_, true};
    }
};

// The private child status distinguishes a normal guest exit, a known
// guest signal, and a Windows or wrapper failure.
inline constexpr DWORD guestExitTag = 0x200, guestSignalTag = 0x300, guestCrashTag = 0x400;
inline constexpr DWORD exitKind(DWORD code) { return code & ~DWORD(255); }

enum class GuestSignal : uint8_t { trap = 5, abort = 6 }; // Darwin signal.h.
struct SignaledExit : std::runtime_error {
    GuestSignal signal;
    bool crash;
    SignaledExit(GuestSignal signal, bool crash, const std::string& message)
        : std::runtime_error(message), signal(signal), crash(crash) {}
    int status() const { return int(crash ? guestCrashTag : guestSignalTag) | int(signal); }
};

inline bool isCrashingSignal(uint32_t signal) {
    // XNU kern_exit.c _proc_is_crashing_signal, using Darwin signal values.
    switch (signal) {
    case 4: case 5: case 6: case 8: case 10: case 11: case 12:
        return true;
    default:
        return false;
    }
}

struct CriticalExit {
    uint32_t pid, code;
    bool signaled;
    std::runtime_error failure() const {
        return std::runtime_error("guest boot stopped: required child " + std::to_string(pid) +
            (signaled ? " terminated by guest signal " : " exited with status ") + std::to_string(code));
    }
};

struct Child {
    Mounts::Membership membership;
    uint32_t pid, group, session;
    Handle process, suspendedThread;
    bool needsBootstrap;
    uint32_t crashBehavior;
    Mounts::Signing signing;
    View identityView;
    ShortInfo info;
    std::optional<DWORD> exitCode() const noexcept {
        DWORD code;
        if (WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(process.get(), &code))
            return {};
        return code;
    }
    std::optional<CriticalExit> criticalExit(DWORD code) const noexcept {
        const auto value = uint32_t(code & 255);
        if ((crashBehavior & spawn_abi::panicOnNonzeroExit) && exitKind(code) == guestExitTag && value)
            return CriticalExit{pid, value, false};
        if ((crashBehavior & spawn_abi::panicOnCrash) && exitKind(code) == guestCrashTag)
            return CriticalExit{pid, value, true};
        return {};
    }
    std::optional<int> status() const {
        auto code = exitCode();
        if (!code) return {};
        if (auto fatal = criticalExit(*code)) throw fatal->failure();
        const auto kind = exitKind(*code);
        if (kind == guestExitTag) return int((*code & 255) << 8);
        if (kind == guestSignalTag || kind == guestCrashTag) return int(*code & 255);
        return 9; // Report unexpected host termination to the guest as SIGKILL.
    }
};

class Table {
    Handle job;
    Handle pidMapping;
    std::shared_ptr<BootMemory> pool;
    std::vector<Child> children;

    uint32_t allocatePid() {
        auto last = &pool->lastPid;
        LONG current = InterlockedCompareExchange(last, 0, 0);
        while (current > 0 && current < INT32_MAX) {
            auto previous = InterlockedCompareExchange(last, current + 1, current);
            if (previous == current) return uint32_t(current + 1);
            current = previous;
        }
        return 0;
    }

    Child* child(uint32_t pid) {
        auto it = std::ranges::find(children, pid, &Child::pid);
        return it == children.end() ? nullptr : &*it;
    }

public:
    bool live(uint32_t pid) const {
        auto it = std::ranges::find(children, pid, &Child::pid);
        return it != children.end() && !it->exitCode();
    }
    static constexpr uint32_t defaultLimit = 9;
    const uint32_t processLimit; // Init plus all live descendants.
    explicit Table(Handle inherited = {}, uint32_t limit = defaultLimit)
        : pidMapping(std::move(inherited)), processLimit(limit) {
        if (limit < 2 || limit > INT32_MAX) throw std::runtime_error("invalid guest process limit");
        children.reserve(std::min(processLimit, defaultLimit) - 1);
        const bool nested = bool(pidMapping);
        if (!nested)
            pidMapping.reset(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(BootMemory), nullptr));
        pool.reset(static_cast<BootMemory*>(MapViewOfFile(pidMapping.get(), FILE_MAP_WRITE, 0, 0,
                                                         sizeof(BootMemory))), UnmapViewOfFile);
        if (!pool) throw std::runtime_error("cannot map guest boot state");
        if (nested) return;
        pool->lastPid = 1;
        job.reset(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION config{};
        config.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
        config.BasicLimitInformation.ActiveProcessLimit = processLimit - 1;
        if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation,
                                             &config, sizeof config))
            throw std::runtime_error("cannot create system process job");
    }

    bool full() const { return children.size() == processLimit - 1; }
    std::shared_ptr<BootMemory> sharedMemory() const { return pool; }
    bool has(uint32_t pid) { return child(pid) != nullptr; }
    Result dirtyStatus(uint32_t pid) {
        auto record = child(pid);
        if (!record || !record->identityView) return {idroid::darwin::ESRCH_, true};
        auto updates = static_cast<const IdentityUpdates*>(record->identityView.get());
        return {IdentityUpdates::load(updates->dirtyStatus)};
    }
    const Mounts::Membership* membership(uint32_t pid) {
        auto record = child(pid);
        return record ? &record->membership : nullptr;
    }
    bool liveMember(uint64_t id) const {
        return std::ranges::any_of(children, [=](const Child& record) {
            auto& ids = record.membership.ids;
            return std::ranges::find(ids, id) != ids.end() && !record.exitCode();
        });
    }
    Result signing(uint32_t pid, QueryIdentity& output, bool wantIdentifier) {
        auto record = child(pid);
        if (!record) return {idroid::darwin::ESRCH_, true};
        if (record->identityView) {
            auto updates = static_cast<const IdentityUpdates*>(record->identityView.get());
            auto result = updates->read(output, wantIdentifier);
            if (result.error || result.value) return result;
        }
        auto& original = record->signing;
        output = {original.flags, uint32_t(original.identifier.size()),
                  wantIdentifier ? original.identifier : std::string{}, record->info};
        return {0};
    }
    std::optional<int> status(uint32_t pid) {
        auto record = child(pid);
        return record ? record->status() : std::nullopt;
    }
    Result signal(uint32_t pid, int signal) {
        using namespace idroid::darwin;
        auto record = child(pid);
        if (!record) return {ESRCH_, true};
        if (!signal) return {0};
        if (signal != 19) return {ENOTSUP_, true}; // SIGCONT
        if (record->status()) return {ESRCH_, true};
        if (record->needsBootstrap) return {ENOTSUP_, true};
        if (record->suspendedThread) {
            if (ResumeThread(record->suspendedThread.get()) == DWORD(-1)) return {EIO_, true};
            record->suspendedThread.reset();
        }
        return {0};
    }
    std::optional<CriticalExit> criticalExit() const noexcept {
        for (const auto& child : children) {
            if (!child.crashBehavior) continue;
            if (auto code = child.exitCode())
                if (auto fatal = child.criticalExit(*code)) return fatal;
        }
        return {};
    }
    bool awaitingCriticalExit() const noexcept {
        return std::ranges::any_of(children, [](const Child& child) {
            return child.crashBehavior && WaitForSingleObject(child.process.get(), 0) == WAIT_TIMEOUT;
        });
    }
    bool liveGroup(uint32_t group, uint32_t session) const {
        return std::ranges::any_of(children, [&](const Child& child) {
            return child.group == group && child.session == session &&
                   WaitForSingleObject(child.process.get(), 0) == WAIT_TIMEOUT;
        });
    }
    void idleUntil(std::chrono::steady_clock::time_point when) const {
        using namespace std::chrono;
        std::array<HANDLE, MAXIMUM_WAIT_OBJECTS> handles;
        DWORD count = 0;
        for (auto& child : children)
            if (WaitForSingleObject(child.process.get(), 0) == WAIT_TIMEOUT)
                handles[count++] = child.process.get();
        if (!count) return;
        auto remaining = ceil<milliseconds>(when - steady_clock::now()).count();
        if (remaining > 0) WaitForMultipleObjects(count, handles.data(), FALSE, DWORD(remaining));
    }

    template<class Write>
    std::optional<Result> wait(int32_t selector, uint32_t group, bool noHang, Write write) {
        using namespace idroid::darwin;
        bool found = false;
        for (auto it = children.begin(); it != children.end(); ++it) {
            bool match = selector > 0 ? it->pid == uint32_t(selector) : selector == -1 ||
                it->group == (selector == 0 ? group : uint32_t(-int64_t(selector)));
            if (!match) continue;
            found = true;
            auto status = it->status();
            if (!status) continue;
            auto pid = it->pid;
            if (!write(pid, *status)) return Result{EFAULT_, true};
            children.erase(it);
            return Result{pid};
        }
        if (!found) return Result{ECHILD_, true};
        if (noHang) return Result{0};
        return std::nullopt;
    }

    template<class BootstrapGrant>
    Result create(const std::filesystem::path& root, const std::filesystem::path& dataRoot,
                  std::string_view guest, Startup state,
                  const std::vector<std::string>& argv, const std::vector<std::string>& env,
                  std::span<const BootDescriptor> descriptors, BootstrapGrant grantBootstrap,
                  const std::shared_ptr<const codesign::BootTrust>& trust, const Mounts* application,
                  bool suspended, bool wantsBootstrap, const spawn_abi::Policy& policy, bool trace,
                  const std::shared_ptr<SharedEntry>& entry) {
        using namespace idroid::darwin;
        if (full()) return {EAGAIN_, true};
        std::filesystem::path target;
        std::string_view installedHash;
        if (application) {
            auto allowed = application->spawnHelpers.find(std::string(guest));
            if (allowed == application->spawnHelpers.end()) return {EACCES_, true};
            installedHash = allowed->second;
            if (auto resolved = applicationExecutable(application->bundle, guest, target); resolved.error) return resolved;
        } else if (auto resolved = executable(root, guest, target); resolved.error) return resolved;
        inbox::Entry program;
        if (!openMountedImage(target, program)) return {ENOENT_, true};
        Mounts::Signing signing;
        try {
            auto file = readMountedImage(program);
            if (application && !matchesInstalledImage(file, installedHash)) {
                if (trace) std::fprintf(stderr, " invalid-installed-helper");
                return {EACCES_, true};
            }
            auto mode = application && root.empty() ? LoadMode::embedded : LoadMode::dynamic;
            auto image = parse(file, mode);
            auto checked = codesign::bootSigning(image, file, trust.get());
            signing = std::move(checked.identity);
            if (image.hasCodeSignature && !(signing.flags & codesign::bootStatusSigned)) {
                if (trace) std::fprintf(stderr, " invalid-system-image-signature");
                return {8, true}; // Darwin ENOEXEC.
            }
            if (policy.systemService()) {
                // Only a verified System Mode init can request this path.
                // The pinned image was opened below the read-only guest root.
                if (!checked.allowsSystemService(state.parent)) {
                    if (trace) std::fprintf(stderr, " unsupported-spawn-policy=system-service-image");
                    return {ENOTSUP_, true};
                }
                if (trace) std::fprintf(stderr, " system-service-image-category=%u",
                                        unsigned(checked.member->constraintCategory));
            } else if (checked.hasImplicitConstraint() || checked.embedded != codesign::EmbeddedLaunchPolicy::none) {
                if (trace) std::fprintf(stderr, " unsupported-spawn-policy=image-launch-constraint");
                return {ENOTSUP_, true};
            }
        } catch (const std::runtime_error&) {
            return {8, true}; // Darwin ENOEXEC.
        }
        if ((policy.processType == spawn_abi::daemonInteractive || policy.processType == spawn_abi::daemonAdaptive)
            && wantsBootstrap && !state.registeredBootstrap)
            return {ENOTSUP_, true};
        if (auto unsupported = policy.unsupportedBehavior()) {
            if (trace) std::fprintf(stderr, " unsupported-spawn-policy=%s", unsupported);
            return {ENOTSUP_, true};
        }
        std::string strings(guest);
        strings.push_back(0);
        if (application) {
            state.applicationChild = 1;
            state.networkMode = uint32_t(application->network);
            for (const auto& path : {application->home, application->bundle}) {
                auto utf8 = path.u8string();
                strings.append(reinterpret_cast<const char*>(utf8.data()), utf8.size());
                strings.push_back(0);
            }
            strings += application->bundleIdentifier;
            strings.push_back(0);
        }
        for (const auto* vector : {&argv, &env}) {
            for (const auto& value : *vector) {
                strings += value;
                strings.push_back(0);
            }
        }
        if (strings.size() > maxText) return {7, true}; // Darwin E2BIG.
        state.pid = allocatePid();
        if (!state.pid) return {EAGAIN_, true};
        if (state.group == childIdentity) state.group = state.pid;
        if (state.session == childIdentity) state.session = state.pid;
        state.arguments = uint32_t(argv.size());
        state.environment = uint32_t(env.size());
        state.textBytes = uint32_t(strings.size());
        if (!Files::validBootFiles(descriptors)) return {EINVAL_, true};
        auto endpoint = wantsBootstrap ? grantBootstrap(state) : BootstrapEndpoint{};
        state.parentPeer = endpoint.peer;
        state.secondaryBootstrap = endpoint.second;
        const bool needsBootstrap = wantsBootstrap && !endpoint.name;
        if (needsBootstrap && !suspended) return {ENOTSUP_, true};
        auto executableHandle = duplicate(program.handle);
        Handle section;
        if (entry) {
            HANDLE inheritedEntry = nullptr;
            DWORD rights = FILE_MAP_READ | ((entry->protection & 2) ? FILE_MAP_WRITE : 0);
            if (application || !DuplicateHandle(GetCurrentProcess(), entry->section.get(), GetCurrentProcess(),
                                                &inheritedEntry, rights, TRUE, 0)) return {EAGAIN_, true};
            section.reset(inheritedEntry);
            state.entryMapping = uintptr_t(inheritedEntry);
            state.entryLength = entry->length;
            state.entryProtection = entry->protection;
        }
        auto counter = application ? Handle{} : duplicate(pidMapping.get());
        if (!application && !counter) return {EAGAIN_, true};
        state.pidMapping = uintptr_t(counter.get());
        state.processLimit = processLimit;
        View identityView;
        Handle identityWriter;
        if (!application) {
            Handle identity(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                               sizeof(IdentityUpdates), nullptr));
            if (!identity) return {ENOMEM_, true};
            identityView.reset(MapViewOfFile(identity.get(), FILE_MAP_READ, 0, 0, sizeof(IdentityUpdates)));
            if (!identityView) return {ENOMEM_, true};
            HANDLE writer = nullptr;
            if (!DuplicateHandle(GetCurrentProcess(), identity.get(), GetCurrentProcess(), &writer,
                                 FILE_MAP_WRITE, TRUE, 0)) return {EAGAIN_, true};
            identityWriter.reset(writer);
            state.identityMapping = uintptr_t(writer);
        }
        auto trustHandle = trust ? duplicate(trust->handle()) : Handle{};
        if (!executableHandle || (trust && !trustHandle)) return {EAGAIN_, true};
        state.executable = uintptr_t(executableHandle.get());
        state.trustMapping = uintptr_t(trustHandle.get());
        state.trustBytes = trust ? uint32_t(trust->size()) : 0;
        auto bootstrapInput = duplicate(endpoint.input.get());
        auto bootstrapOutput = duplicate(endpoint.output.get());
        if (endpoint.name && (!bootstrapInput || !bootstrapOutput)) return {EAGAIN_, true};
        state.bootstrapName = endpoint.name;
        state.bootstrapInput = uintptr_t(bootstrapInput.get());
        state.bootstrapOutput = uintptr_t(bootstrapOutput.get());
        state.descriptorCount = uint32_t(descriptors.size());
        auto bytes = DWORD(sizeof state + descriptors.size_bytes() + strings.size());
        Handle memory(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, bytes, nullptr));
        if (!memory) return {ENOMEM_, true};
        View view(MapViewOfFile(memory.get(), FILE_MAP_WRITE, 0, 0, bytes));
        if (!view) return {ENOMEM_, true};
        auto writable = const_cast<uint8_t*>(static_cast<const uint8_t*>(view.get()));
        std::memcpy(writable, &state, sizeof state);
        if (!descriptors.empty()) std::memcpy(writable + sizeof state, descriptors.data(), descriptors.size_bytes());
        std::memcpy(writable + sizeof state + descriptors.size_bytes(), strings.data(), strings.size());
        HANDLE copy = nullptr;
        if (!DuplicateHandle(GetCurrentProcess(), memory.get(), GetCurrentProcess(), &copy,
                             FILE_MAP_READ, TRUE, 0)) return {EAGAIN_, true};
        Handle shared(copy);
        auto out = duplicate(GetStdHandle(STD_OUTPUT_HANDLE)), err = duplicate(GetStdHandle(STD_ERROR_HANDLE));
        if (trace && !application && state.parent == 1) {
            std::wstring directory(32768, 0);
            auto size = GetEnvironmentVariableW(L"IUWP_BOOT_TRACE_DIR", directory.data(), DWORD(directory.size()));
            if (size && size < directory.size()) {
                directory.resize(size);
                auto log = std::filesystem::path(directory) / (std::to_wstring(state.pid) + L".stderr.log");
                SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
                Handle stream(CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security,
                                          CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
                if (stream) err = std::move(stream);
            }
        }
        std::vector<HANDLE> inherited{shared.get(), executableHandle.get()};
        if (counter) inherited.push_back(counter.get());
        if (identityWriter) inherited.push_back(identityWriter.get());
        if (section) inherited.push_back(section.get());
        if (trustHandle) inherited.push_back(trustHandle.get());
        if (out) inherited.push_back(out.get());
        if (err) inherited.push_back(err.get());
        if (bootstrapInput && bootstrapOutput) {
            inherited.push_back(bootstrapInput.get());
            inherited.push_back(bootstrapOutput.get());
        }
        SIZE_T attrBytes = 0;
        // Descendants automatically join their parent's Windows Job. Only
        // the root owns the Job handle so its exit always tears down the tree.
        DWORD attributeCount = job ? 2 : 1;
        InitializeProcThreadAttributeList(nullptr, attributeCount, 0, &attrBytes);
        std::vector<uint8_t> storage(attrBytes);
        auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(attributes, attributeCount, 0, &attrBytes)) return {EAGAIN_, true};
        std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
            owned(attributes, DeleteProcThreadAttributeList);
        HANDLE owner = job.get();
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                       inherited.size() * sizeof(HANDLE), nullptr, nullptr) ||
            (owner && !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &owner,
                                       sizeof owner, nullptr, nullptr))) return {EAGAIN_, true};

        std::wstring host(32768, 0);
        auto length = GetModuleFileNameW(nullptr, host.data(), DWORD(host.size()));
        if (!length || length >= host.size()) return {EIO_, true};
        host.resize(length);
        auto rootArgument = root.empty() ? std::wstring{} : (root / L".").wstring();
        auto command = L"iuwp --system-child " + std::to_wstring(uintptr_t(shared.get())) + L" " +
            std::to_wstring(bytes) + L" \"" + rootArgument + (trace ? L"\" 1" : L"\" 0");
        if (!dataRoot.empty()) command += L" \"" + (dataRoot / L".").wstring() + L"\"";
        wchar_t system[MAX_PATH]{};
        length = GetSystemWindowsDirectoryW(system, MAX_PATH);
        if (!length || length >= MAX_PATH) return {EIO_, true};
        std::wstring environment = L"SystemRoot=";
        environment += system;
        environment.push_back(0);

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdOutput = out.get();
        startup.StartupInfo.hStdError = err.get();
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION process{};
        DWORD flags = EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
        // Leave CPU priority boosts enabled for adaptive workers. Their
        // scheduling remains local to Windows, independent of Mach importance.
        if (policy.processType == spawn_abi::daemonAdaptive) flags |= NORMAL_PRIORITY_CLASS;
        if (suspended) flags |= CREATE_SUSPENDED;
        if (!CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE, flags,
                            environment.data(), system, &startup.StartupInfo, &process)) return {EAGAIN_, true};
        Handle thread(process.hThread);
        children.push_back({state.membership, state.pid, state.group, state.session, Handle(process.hProcess),
                            suspended ? std::move(thread) : Handle{}, needsBootstrap, policy.crashBehavior,
                            std::move(signing), std::move(identityView),
                            ShortInfo::make(state.pid, state.parent, state.group, guest, state.credentials.uid,
                                            state.credentials.groups[0], state.credentials.gid)});
        if (trace) {
            std::fprintf(stderr, " pid=%u host-pid=%lu suspended=%d%s", state.pid, process.dwProcessId,
                         suspended, needsBootstrap ? " bootstrap-pending" : "");
            if (application) std::fprintf(stderr, " app-parent-host-pid=%lu", GetCurrentProcessId());
        }
        return {state.pid};
    }
};
}
