#pragma once
#include "display.hpp"
#include "trust_service.hpp"
#include "kernel/darwin.h"
#include "kernel/macho.h"
#include "../third_party/x86sim/macho.h"
#include "kernel/path.h"
#include "kernel/vm.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include "mutations.hpp"
#include "volume.hpp"
#include "flock.hpp"
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace iuwp {
struct BootstrapEndpoint;
struct NotificationEndpoint;
struct SharedEntry;
namespace codesign { class BootTrust; }
namespace system_process { class Table; }
class GuestSocket;
class Necp;
class LegacyQueue;
enum class NetworkMode { off, loopback, client };

inline bool randomBytes(void* buffer, ULONG count) {
    return BCryptGenRandom(nullptr, static_cast<PUCHAR>(buffer), count,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}

struct Result {
    uint64_t value;
    bool error = false;
    std::optional<uint32_t> second{};
};

enum class PipeEnd { none, read, write };

// Private to one boot tree. Names are guest bytes, never host object names.
struct BootMemory {
    static constexpr size_t capacity = 16u << 20;
    struct Object {
        char name[32];
        uint32_t uid, gid, mode, offset;
        LONG length;
    };
    LONG busy;
    uint32_t used, count;
    Object objects[128];
    alignas(64) uint8_t data[capacity];

    struct Lock {
        BootMemory* owner = nullptr;
        explicit Lock(BootMemory& pool) {
            for (int i = 0; i < 100; ++i) {
                if (!InterlockedCompareExchange(&pool.busy, 1, 0)) { owner = &pool; break; }
                Sleep(1);
            }
        }
        ~Lock() { if (owner) InterlockedExchange(&owner->busy, 0); }
    };
};

// Boot children pass only synthetic descriptors. This table never grants a host handle.
struct BootDescriptor {
    uint32_t fd, flags, console;
    static constexpr uint32_t allowedFlags = idroid::darwin::O_ACCMODE_ | idroid::darwin::O_NONBLOCK_ |
                                             idroid::darwin::O_APPEND_ | idroid::darwin::O_CLOFORK_;
};
inline constexpr size_t maxBootDescriptors = 64;

struct Mounts {
    struct Membership {
        std::array<uint64_t, 2> ids{};
        std::array<uint32_t, 2> roles{};
        int32_t jetsamPriority = -1;
        uint32_t memoryLimitMB = 0, threadLimit = 0, role = 0;
        uint32_t crashCount = 0, throttleSeconds = 0;
        uint32_t portSoftLimit = 0, portHardLimit = 0;
    };
    Membership membership{};
    struct Credentials {
        uint32_t uid = 0, gid = 0, groupCount = 1;
        std::array<uint32_t, 16> groups{};

        bool valid() const {
            if (uid > INT32_MAX || gid > INT32_MAX || !groupCount || groupCount > groups.size() ||
                groups.front() != gid) return false;
            if (!uid) return !gid && groupCount == 1;
            return std::ranges::all_of(std::span(groups).first(groupCount), [](uint32_t group) {
                return group && group <= INT32_MAX;
            });
        }
    } credentials{};
    bool registeredBootstrap = false, nanoAllocator = false, foregroundApplication = false;
    bool init = false;
    uint32_t systemPid = 0, systemParent = 0, systemAuditVersion = 0;
    uint32_t parentVersion = 0;
    uint64_t processUniqueId = 0, parentUniqueId = 0;
    uint32_t systemGroup = 0, systemSession = 0, systemSignalMask = 0;
    uint32_t systemPortHardLimit = 0;
    // Private worker state. Only the host maps it into the process.
    uint32_t* systemDirtyStatus = nullptr;
    using Login = std::array<char, 256>;
    Login systemLogin{};
    std::vector<BootDescriptor> systemFiles;
    struct Exec {
        std::string path;
        std::vector<std::string> args, env;
        std::vector<BootDescriptor> files;
        uint32_t signalMask, group, session;
        Login login;
        bool keepBootstrap = false, registeredBootstrap = false, keepRegisteredMemory = false;
        Membership membership{};
        Credentials credentials{};
        bool systemService = false;
        uint32_t bootstrap = 0, registered = 0;
    };
    std::function<Result(Exec)> replaceImage;
    struct ExecutionBudget {
        std::chrono::steady_clock::time_point deadline{};
        uint64_t remaining = 0;
    };
    std::shared_ptr<ExecutionBudget> execBudget;
    std::shared_ptr<system_process::Table> systemChildren;
    uint32_t bootProcessLimit = 0;
    std::shared_ptr<BootstrapEndpoint> systemBootstrap;
    // An explicitly authorized application can inherit one notification service.
    std::shared_ptr<NotificationEndpoint> notificationService;
    std::shared_ptr<SharedEntry> registeredMemory;
    struct Signing {
        static constexpr size_t maxDerEntitlements = 64 * 1024;

        uint32_t flags = 0;
        std::string identifier;
        bool panicCrashEntitled = false;
        bool verifiedInitParent = false;
        bool systemServiceLauncher = false;
        uint32_t derEntitlementsError = idroid::darwin::EINVAL_;
        bool serviceProxy = false;
        bool lowSpaceWritesEntitled = false;
        std::vector<uint8_t> derEntitlements{};
    };
    Signing signing;
    std::shared_ptr<const codesign::BootTrust> bootTrust;
    trust::Client systemTrust;
    trust::Channel* trustServer = nullptr;
    std::filesystem::path home;
    std::filesystem::path systemData;
    std::filesystem::path bundle;
    std::filesystem::path sysroot;
    std::filesystem::path runtime;
    std::vector<std::string_view> runtimeLibraries;
    bool localInfo = false;
    bool localPasteboard = false, isolatedPasteboard = false;
    std::filesystem::path executable, interpreter;
    std::filesystem::path cache;
    std::string cacheName, executableName, bundleIdentifier;
    std::map<std::string, std::string> spawnHelpers;
    bool applicationChild = false;
    Display display;
    Present present;
    SceneVisibility* visibility = nullptr;
    PollPointer pollPointer;
    PollInput pollInput;
    std::function<bool(bool wheelOnly)> inputWaiting;
    PickDocument pickDocument;
    std::vector<std::string> environment;
    std::function<bool()> cancelled;
    bool interactive = false;
    NetworkMode network = NetworkMode::off;
    uint64_t instructionLimit = 0;
    uint32_t timeoutMs = 0;

    bool systemMode() const { return !applicationChild && (init || systemPid); }

    static uint32_t resolve(const std::filesystem::path& base, std::string_view path, std::wstring& host) {
        using namespace idroid::darwin;
        if (base.empty() || path.empty()) return ENOENT_;
        host = L"\\\\?\\" + base.native();
        while (true) {
            auto sep = path.find('/');
            auto part = path.substr(0, sep);
            if (part.empty() || part.back() == '.' || part.back() == ' ' ||
                part.find_first_of("\\:*?\"<>|") != std::string_view::npos) return EACCES_;
            wchar_t component[256];
            int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()),
                                        component, 255);
            if (!n) return EINVAL_;
            host += L'\\';
            host.append(component, n);
            auto attrs = GetFileAttributesW(host.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
                return ELOOP_;
            if (sep == path.npos) break;
            path.remove_prefix(sep + 1);
        }
        return 0;
    }
    static constexpr std::string_view app = "/App/";
    static constexpr std::string_view data = "/Data/";
    static constexpr std::string_view systemDataRoot = "/private/var";
    static constexpr std::string_view runtimeRoot = "/Runtime/";
    static constexpr std::string_view uiLibrary = "iUWPUIKit.dylib";
    static constexpr std::string_view pasteboardLibrary = "iUWPPasteboard.dylib";
    static constexpr std::string_view localPlist = "Application.plist";
};

class Files {
    struct Directory {
        // Windows advances a whole batch in one call. Keep the unconsumed
        // part until the guest supplies space for each complete dirent.
        std::vector<uint64_t> batch;
        size_t offset = 0;
        uint64_t position = 0, skip = 0;
        bool eof = false;
    };
    // dup shares the Windows handle (and its file position), directory
    // iteration state, virtual-file cursor and signed ranges. The close
    // flags are properties of each individual Darwin descriptor.
    struct Description {
        std::shared_ptr<BootMemory> pool;
        BootMemory::Object* object = nullptr;
        uint64_t signedStart = 0, signedLength = 0, cursor = 0;
        Directory directory{};
        std::shared_ptr<GuestSocket> socket;
        std::shared_ptr<Necp> necp;
        std::shared_ptr<LegacyQueue> queue;
        PipeEnd pipeEnd = PipeEnd::none;
        bool nonblocking = false;
    };
    struct File {
        HANDLE handle;
        bool readable, writable, readOnlyMount;
        uint8_t console = 0;
        std::string name{};
        uint32_t flags = 0;
        std::shared_ptr<Description> description = std::make_shared<Description>();
        uint64_t guard = 0;
        uint32_t guardFlags = 0;
        std::string_view contents{}; // Immutable guest data with static lifetime.
        bool virtualDirectory() const { return !handle && (flags & idroid::darwin::O_DIRECTORY_); }
    };
    std::map<uint64_t, File> files{
        {0, {nullptr, true, false, false, false, "/dev/null"}},
        {1, {nullptr, false, true, false, 1, "/dev/console", idroid::darwin::O_WRONLY_}},
        {2, {nullptr, false, true, false, 2, "/dev/console", idroid::darwin::O_WRONLY_}}
    };
    Mounts mounts;
    // A boot can place both guest volumes on the same Windows drive.
    // Use the mount order for st_dev and fsid, reserving zero for devices.
    uint32_t guestDevice(uint32_t serial, std::string_view path) const {
        if (!hasSystemData()) return serial;
        return within(path, Mounts::systemDataRoot) ? 2 : 1;
    }
    std::string cwd = "/";
    mutations::MountRoots readOnlyRoots;
    FileLocks fileLocks;
    using FileId = std::pair<uint32_t, uint64_t>;
    std::map<FileId, std::string> known;
    static constexpr FileId appDirectory{0, 3}; // device 0 also holds null and console
    static constexpr FileId passwdId{0, 4};
    static constexpr FileId hostsId{0, 5};
    static constexpr FileId randomId{0, 6};
    static constexpr FileId urandomId{0, 7};
    static constexpr std::string_view randomPath = "/dev/random", urandomPath = "/dev/urandom";

    static uint64_t randomInode(std::string_view name) {
        return name == randomPath ? randomId.second : name == urandomPath ? urandomId.second : 0;
    }
    static constexpr std::string_view hosts = "127.0.0.1 localhost\n::1 localhost\n";
    // Darwin's file-based account lookup needs a home for the mobile UID.
    // The records live entirely in the guest and never name Windows users.
    static constexpr std::string_view passwd =
        "root:*:0:0:System Administrator:/var/root:/bin/sh\n"
        "mobile:*:501:501:Mobile User:/Data:/bin/sh\n";
    uint64_t executableInode = 0;

    static DWORD readContents(std::string_view bytes, uint64_t offset, void* dest, DWORD length) {
        if (offset >= bytes.size() || !length) return 0;
        auto count = std::min<size_t>(length, bytes.size() - offset);
        std::memcpy(dest, bytes.data() + offset, count);
        return DWORD(count);
    }

    static Result failure() {
        using namespace idroid::darwin;
        switch (GetLastError()) {
        case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return {ENOENT_, true};
        case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return {EEXIST_, true};
        case ERROR_SHARING_VIOLATION: case ERROR_ACCESS_DENIED: return {EACCES_, true};
        case ERROR_DISK_FULL: return {ENOSPC_, true};
        default: return {EIO_, true};
        }
    }

public:
    static FILE_ID_INFO identity(const std::filesystem::path& path) {
        auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (handle == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open loader file for metadata");
        FILE_ID_INFO info{};
        auto ok = GetFileInformationByHandleEx(handle, FileIdInfo, &info, sizeof info);
        CloseHandle(handle);
        if (!ok) throw std::runtime_error("cannot determine loader file identity");
        return info;
    }
    Files() = default;
    Files(const Files&) = delete;
    Files& operator=(const Files&) = delete;
    ~Files() { while (!files.empty()) close(files.begin()->first); }
    void mount(const Mounts& paths) {
        readOnlyRoots.clear();
        mounts = paths;
        cwd = hasHome() ? "/Data" : "/";
        if (paths.systemParent) {
            using namespace idroid::darwin;
            if (!validBootFiles(paths.systemFiles)) throw std::runtime_error("invalid inherited guest descriptors");
            files.clear();
            for (auto file : paths.systemFiles) {
                auto mode = file.flags & O_ACCMODE_;
                File entry{nullptr, mode != O_WRONLY_, mode != O_RDONLY_, false, uint8_t(file.console),
                           file.console ? "/dev/console" : "/dev/null", file.flags};
                entry.description->nonblocking = (file.flags & O_NONBLOCK_) != 0;
                files.emplace(file.fd, std::move(entry));
            }
        }
        if (hasHome() && !mounts.sysroot.empty()) known[passwdId] = "/etc/passwd";
        if (paths.network != NetworkMode::off) known[hostsId] = "/etc/hosts";
        known[randomId] = randomPath;
        known[urandomId] = urandomPath;
        for (auto name : mounts.runtimeLibraries)
            remember(mounts.runtime / name, std::string(Mounts::runtimeRoot) + std::string(name));
        if (standaloneApp()) {
            known[appDirectory] = "/App";
            executableInode = remember(mounts.executable, mounts.executableName).second;
        }
    }
    struct SpawnFile {
        uint32_t flags;
        uint8_t console;
        bool synthetic, guarded, explicitInherit = false;
    };
    enum class Transfer { spawn, exec };
    std::map<uint32_t, SpawnFile> spawnFiles(Transfer transfer) const {
        std::map<uint32_t, SpawnFile> snapshot;
        for (auto& [fd, file] : files) {
            if (transfer == Transfer::spawn && (file.flags & idroid::darwin::O_CLOFORK_)) continue;
            bool synthetic = !file.handle && !file.guardFlags &&
                (file.name == "/dev/null" || file.name == "/dev/console");
            uint32_t flags = file.flags & ~idroid::darwin::O_NONBLOCK_;
            if (file.description->nonblocking) flags |= idroid::darwin::O_NONBLOCK_;
            snapshot.emplace(uint32_t(fd), SpawnFile{flags, file.console, synthetic, file.guardFlags != 0});
        }
        return snapshot;
    }
    bool spawnAtDefaultDirectory() const { return cwd == (hasHome() ? "/Data" : "/"); }
    static bool validBootFiles(std::span<const BootDescriptor> descriptors) {
        using namespace idroid::darwin;
        if (descriptors.size() > maxBootDescriptors) return false;
        uint32_t last = 0;
        bool first = true;
        for (auto file : descriptors) {
            if ((!first && file.fd <= last) || file.fd >= descriptorLimit || file.console > 2 ||
                (file.flags & ~BootDescriptor::allowedFlags) ||
                (file.flags & O_ACCMODE_) == O_ACCMODE_) return false;
            first = false;
            last = file.fd;
        }
        return true;
    }
    static constexpr uint32_t spawnDescriptorLimit() { return descriptorLimit; }
    bool hasHome() const { return !mounts.home.empty(); }
    bool systemMode() const { return mounts.systemMode(); }
    bool hasSystemData() const { return systemMode() && !mounts.systemData.empty(); }
    bool standaloneApp() const {
        return mounts.bundle.empty() && !mounts.executable.empty() && mounts.executableName.starts_with(Mounts::app);
    }
    bool hasRuntime() const { return !mounts.runtime.empty(); }

    FileId remember(const std::filesystem::path& file, const std::string& guest) {
        auto info = identity(file);
        FileId id{guestDevice(uint32_t(info.VolumeSerialNumber), guest), 0};
        std::memcpy(&id.second, info.FileId.Identifier, sizeof id.second);
        if (guest.starts_with('/')) known[id] = guest;
        return id;
    }
    const std::string* pathFor(uint32_t device, uint64_t inode) const {
        auto it = known.find({device, inode});
        return it == known.end() ? nullptr : &it->second;
    }

private:
    static constexpr uint32_t executeOnly = 0x40000000; // XNU O_EXEC, part of O_SEARCH

    static bool within(std::string_view path, std::string_view root) {
        return path.starts_with(root) && (path.size() == root.size() || path[root.size()] == '/');
    }
    std::string_view dataRoot() const {
        return hasSystemData() ? Mounts::systemDataRoot : Mounts::data.substr(0, Mounts::data.size() - 1);
    }
    const std::filesystem::path& dataDirectory() const {
        return hasSystemData() ? mounts.systemData : mounts.home;
    }
    std::string_view dataRelative(std::string_view path) const {
        return path.substr(std::min(path.size(), dataRoot().size() + 1));
    }

    static constexpr uint32_t apfsVolumeType = 0x1a;
    std::string_view volumeRoot(std::string_view path) const {
        for (auto name : {std::string_view("/App"), dataRoot(), std::string_view("/Runtime")})
            if (within(path, name)) return name;
        return "/";
    }

    uint32_t volumeType(std::string_view root) const {
        return mounts.systemMode() && (root == "/" || root == Mounts::systemDataRoot) ? apfsVolumeType : 1;
    }

    Result normalize(std::string_view path, int32_t dir, std::string& name) const {
        using namespace idroid::darwin;
        if (path.empty()) return {ENOENT_, true};
        if (!path.starts_with('/')) {
            if (dir != AT_FDCWD_) {
                if (dir < 0 || !files.contains(dir)) return {EBADF_, true};
                auto& file = files.at(dir);
                if (!(file.flags & O_DIRECTORY_)) return {ENOTDIR_, true};
                name = file.name;
            } else name = cwd;
            if (path != ".") {
                if (!name.ends_with('/')) name += '/';
                name += path;
            }
        } else name = path;
        if (name.size() >= idroid::path::kMax) return {ENAMETOOLONG_, true};
        // Darwin treats repeated separators as one. Normalize before mount
        // selection so //App and //Data cannot fall through to the sysroot.
        size_t used = 0;
        for (auto ch : name)
            if (ch != '/' || !used || name[used - 1] != '/') name[used++] = ch;
        name.resize(used);
        // Preserve Darwin's root aliases without following host symlinks.
        if (mounts.systemMode() && (within(name, "/etc") || within(name, "/var") || within(name, "/tmp"))) {
            name.insert(0, "/private");
            if (name.size() >= idroid::path::kMax) return {ENAMETOOLONG_, true};
        }
        return {0};
    }

    Result dataPath(std::string_view path, int32_t dir, std::string& name, bool directory) const {
        using namespace idroid::darwin;
        auto result = normalize(path, dir, name);
        if (result.error) return result;
        if (!within(name, dataRoot())) return {EROFS_, true};
        if (dataRelative(name).empty()) return {EBUSY_, true};
        if (dataDirectory().empty()) return {ENOENT_, true};
        if (name.back() == '/') {
            if (!directory) return {ENOTDIR_, true};
            name.pop_back();
        }
        return {0};
    }

public:
    static constexpr uint64_t descriptorLimit = 256;
private:
    std::array<uint64_t, descriptorLimit> generations{};
public:
    uint64_t generation(uint64_t fd) const { return fd < descriptorLimit ? generations[fd] : 0; }
    enum class Change { mkdir, unlink, rmdir };
    Result setTimes(std::string_view path, const FILETIME& accessed, const FILETIME& modified) {
        using namespace idroid::darwin;
        std::string name;
        auto result = dataPath(path, AT_FDCWD_, name, false);
        if (result.error) return result;
        // Keep the verified parent chain open until the timestamp update
        // completes. The leaf must also pass the link and device checks.
        mutations::Path item;
        if (int e = item.resolve(dataDirectory(), dataRelative(name)))
            return {uint32_t(e), true};
        mutations::Item leaf;
        if (int e = mutations::open(item.parent, item.leaf, FILE_WRITE_ATTRIBUTES, FILE_OPEN, 0,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, leaf.handle, leaf.info))
            return {uint32_t(e), true};
        return SetFileTime(leaf.handle, nullptr, &accessed, &modified) ? Result{0} : failure();
    }

    Result change(Change operation, std::string_view path, int32_t dir) {
        std::string name;
        auto result = dataPath(path, dir, name, operation != Change::unlink);
        if (result.error) return result;
        auto action = operation == Change::mkdir ? dataMkdir : operation == Change::rmdir ? dataRmdir : dataUnlink;
        auto error = action(dataDirectory(), dataRelative(name));
        return {uint32_t(error), error != 0};
    }

    Result rename(std::string_view from, int32_t source, std::string_view to, int32_t target, uint32_t flags) {
        using namespace idroid::darwin;
        constexpr uint32_t exclusive = 4, noFollowAny = 0x10;
        if (flags & ~(exclusive | noFollowAny)) return {ENOTSUP_, true};
        std::string oldName, newName;
        auto first = dataPath(from, source, oldName, false);
        if (first.error) return first;
        auto second = dataPath(to, target, newName, false);
        if (second.error) return second;
        auto error = dataRename(dataDirectory(), dataRelative(oldName), dataRelative(newName), flags & exclusive);
        if (error) return {uint32_t(error), true};
        // Relative operations on a directory descriptor follow that directory
        // after it (or one of its parents) has been renamed.
        auto prefix = oldName + "/";
        if (cwd == oldName || cwd.starts_with(prefix))
            cwd.replace(0, oldName.size(), newName);
        for (auto& [fd, file] : files)
            if (file.name == oldName || file.name.starts_with(prefix))
                file.name.replace(0, oldName.size(), newName);
        return {0};
    }

    Result sharedObject(std::shared_ptr<BootMemory> pool, const std::string& name, bool unlink,
                        uint32_t flags, uint32_t mode, const Mounts::Credentials& creds) {
        using namespace idroid::darwin;
        if (name.empty() || name.size() >= sizeof(BootMemory::Object::name)) return {EINVAL_, true};
        bool write = (flags & O_ACCMODE_) == O_RDWR_;
        if (!unlink && ((flags & ~(O_RDWR_ | O_CREAT_ | O_EXCL_ | O_CLOEXEC_)) ||
            ((flags & O_ACCMODE_) != O_RDONLY_ && !write))) return {EINVAL_, true};
        if (!unlink && files.size() >= descriptorLimit) return {EMFILE_, true};
        BootMemory::Lock lock(*pool);
        if (!lock.owner) return {EAGAIN_, true};
        auto end = pool->objects + pool->count;
        auto object = std::find_if(pool->objects, end, [&](auto& item) { return name == item.name; });
        if (object == end) {
            if (unlink || !(flags & O_CREAT_)) return {ENOENT_, true};
            if (pool->count == std::size(pool->objects)) return {ENOSPC_, true};
            ++pool->count;
            std::memcpy(object->name, name.c_str(), name.size() + 1);
            object->uid = creds.uid;
            object->gid = creds.groups[0];
            object->mode = mode & 0777;
        } else if (unlink) {
            if (creds.uid && creds.uid != object->uid) return {EACCES_, true};
            // Keep storage alive for descriptors and mappings until boot teardown.
            object->name[0] = 0;
            return {0};
        } else {
            if ((flags & O_CREAT_) && (flags & O_EXCL_)) return {EEXIST_, true};
            auto last = creds.groups.begin() + creds.groupCount;
            unsigned shift = creds.uid == object->uid ? 6 :
                std::find(creds.groups.begin(), last, object->gid) != last ? 3 : 0;
            auto required = write ? 6u : 4u;
            if (creds.uid && ((object->mode >> shift) & required) != required) return {EACCES_, true};
        }
        uint64_t fd = 0;
        while (files.contains(fd)) ++fd;
        File file{nullptr, true, write, false, 0, {}, (flags & O_ACCMODE_) | O_CLOEXEC_};
        file.description->pool = std::move(pool);
        file.description->object = object;
        files.emplace(fd, std::move(file));
        return {fd};
    }
    bool sharedObject(uint64_t fd) const {
        return files.contains(fd) && files.at(fd).description->object;
    }
    Result open(std::string_view path, uint32_t flags, bool metadata = false,
                int32_t dir = idroid::darwin::AT_FDCWD_) {
        using namespace idroid::darwin;
        std::string name;
        auto result = normalize(path, dir, name);
        if (result.error) return result;
        if (name.size() > 1 && name.back() == '/') {
            flags |= O_DIRECTORY_;
            name.pop_back();
        }
        path = name;
        if (files.size() >= descriptorLimit) return {EMFILE_, true};
        auto mode = flags & O_ACCMODE_;
        if (mode == O_ACCMODE_ || (flags & ~(O_ACCMODE_ | O_CREAT_ | O_EXCL_ | O_TRUNC_ |
            O_APPEND_ | O_NONBLOCK_ | O_CLOEXEC_ | O_NOCTTY_ | O_NOFOLLOW_ | O_NOFOLLOW_ANY_ |
            O_DIRECTORY_ | O_CLOFORK_ | O_EVTONLY_ | executeOnly))) return {EINVAL_, true};
        // Directory observers open the target without O_DIRECTORY. Keep
        // only metadata access, even if the existing target is a file.
        bool events = flags & O_EVTONLY_;
        if (events && (mode || (flags & (O_CREAT_ | O_TRUNC_ | O_APPEND_ | O_EXCL_ | executeOnly))))
            return {EINVAL_, true};
        metadata |= events;
        bool search = flags & executeOnly;
        if (search && (!(flags & O_DIRECTORY_) || mode || (flags & (O_CREAT_ | O_TRUNC_ | O_APPEND_))))
            return {EINVAL_, true};
        bool writable = mode != O_RDONLY_, readable = !events && !search && mode != O_WRONLY_;
        if (!writable && (flags & O_TRUNC_)) return {EINVAL_, true};
        uint64_t fd = 0;
        while (files.contains(fd)) ++fd;
        bool localHosts = mounts.network != NetworkMode::off && (path == "/etc/hosts" || path == "/private/etc/hosts");
        if (localHosts || (hasHome() && !mounts.sysroot.empty() && (path == "/etc/passwd" || path == "/private/etc/passwd"))) {
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            if (flags & O_DIRECTORY_) return {ENOTDIR_, true};
            File file{nullptr, readable, false, true, false, name, flags};
            file.contents = localHosts ? hosts : passwd;
            files.emplace(fd, std::move(file));
            return {fd};
        }
        if (randomInode(path)) {
            if (flags & O_DIRECTORY_) return {ENOTDIR_, true};
            if ((flags & O_CREAT_) && (flags & O_EXCL_)) return {EEXIST_, true};
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            // Both Darwin devices read from the same system random source.
            // The guest receives neither a Windows handle nor reseed access.
            File file{nullptr, readable, false, true, 0, name, flags};
            file.description->nonblocking = (flags & O_NONBLOCK_) != 0;
            files.emplace(fd, std::move(file));
            return {fd};
        }
        if (path == "/dev/null" || path == "/dev/console") {
            if (flags & O_DIRECTORY_) return {ENOTDIR_, true};
            if ((flags & O_CREAT_) && (flags & O_EXCL_)) return {EEXIST_, true};
            // A reopened guest console writes to the diagnostic stream.
            // It never acquires a handle to the host's interactive input.
            uint8_t stream = path == "/dev/console" ? 2 : 0;
            files.emplace(fd, File{nullptr, readable, writable, false, stream, name, flags});
            return {fd};
        }
        std::filesystem::path base;
        bool readOnlyMount = false, firmware = false;
        if (path == "/App" || path.starts_with(Mounts::app)) {
            readOnlyMount = true;
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            base = mounts.bundle;
            if (standaloneApp()) {
                // A standalone image has a guest bundle directory, but the
                // host directory containing the image is never mounted.
                if (path == "/App") {
                    files.emplace(fd, File{nullptr, readable, false, true, false, name, flags | O_DIRECTORY_});
                    return {fd};
                }
                if (path != mounts.executableName) return {ENOENT_, true};
                base = mounts.executable.parent_path();
            }
            path.remove_prefix(std::min(path.size(), Mounts::app.size()));
            if (mounts.localInfo && path == "Info.plist") {
                base = mounts.runtime;
                path = Mounts::localPlist;
            }
        } else if (path == "/Runtime" || path.starts_with(Mounts::runtimeRoot)) {
            if (!hasRuntime()) return {ENOENT_, true};
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            readOnlyMount = true;
            base = mounts.runtime;
            path.remove_prefix(std::min(path.size(), Mounts::runtimeRoot.size()));
        } else if (within(path, dataRoot())) {
            base = dataDirectory();
            path = dataRelative(path);
        } else if (within(path, "/Data")) {
            return {ENOENT_, true};
        } else if (path.starts_with('/')) {
            readOnlyMount = true;
            if (mounts.sysroot.empty()) return {EACCES_, true};
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            base = mounts.sysroot;
            firmware = true;
            path.remove_prefix(1);
        }
        std::string snapshot;
        if (base.empty()) return {ENOENT_, true};
        if (path.empty()) {
            if (writable || (flags & O_CREAT_)) return {EISDIR_, true};
            flags |= O_DIRECTORY_;
        } else if (readOnlyMount) {
            // Preserve the daemon's guest paths for fcntl and openat. The
            // firmware snapshot is read-only, including its SQLite directory.
            if (mounts.trustServer) {
                constexpr std::string_view db = "private/var/protected/trustd";
                constexpr std::string_view source = "System/Library/Security/Certificates.bundle/ValidProduction";
                if (path == db) path = source;
                else if (path.starts_with(db)) {
                    auto suffix = path.substr(db.size());
                    if (suffix == "/valid.sqlite3") suffix = "/valid.sqlite";
                    else if (suffix != "/ValidCacheFiles" && !suffix.starts_with("/ValidCacheFiles/")) suffix = {};
                    if (!suffix.empty()) {
                        snapshot = std::string(source) + std::string(suffix);
                        path = snapshot;
                    }
                }
            }
        }
        DWORD access = readable ? GENERIC_READ : 0;
        if (search) access = FILE_TRAVERSE | FILE_READ_ATTRIBUTES;
        if (writable) access |= flags & O_APPEND_ ? FILE_APPEND_DATA : GENERIC_WRITE;
        if (metadata) access = FILE_READ_ATTRIBUTES;
        if ((flags & O_DIRECTORY_) && (writable || (flags & O_CREAT_))) return {EISDIR_, true};
        // Resolve read-only files with the same pinned ancestor chain as
        // /Data. Keep validated image contents stable until the fd closes.
        DWORD sharing = FILE_SHARE_READ | FILE_SHARE_DELETE | (readOnlyMount && !metadata ? 0 : FILE_SHARE_WRITE);
        if (!path.empty()) {
            mutations::Path item;
            // Only the host prefix and fixed firmware roots are pinned.
            // Reopen and inspect the final handle on every stat/open.
            auto roots = readOnlyMount && (base == mounts.bundle || base == mounts.runtime ||
                                          base == mounts.sysroot) ? &readOnlyRoots : nullptr;
            if (int e = item.resolve(base, path, roots, firmware)) return {uint32_t(e), true};
            ULONG disposition = !(flags & O_CREAT_) ? FILE_OPEN : flags & O_EXCL_ ? FILE_CREATE : FILE_OPEN_IF;
            ULONG options = (flags & O_DIRECTORY_) ? FILE_DIRECTORY_FILE : metadata ? 0 : FILE_NON_DIRECTORY_FILE;
            HANDLE h = nullptr;
            BY_HANDLE_FILE_INFORMATION info{};
            if (int e = mutations::open(item.parent, item.leaf, access, disposition, options,
                                       sharing, h, info))
                return {uint32_t(e), true};
            if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) flags |= O_DIRECTORY_;
            // Defer destructive operations until the final handle has been
            // checked for links, including a hard link to a file outside home.
            if ((flags & O_TRUNC_) && !SetEndOfFile(h)) {
                auto failed = failure();
                CloseHandle(h);
                return failed;
            }
            files.emplace(fd, File{h, readable, writable, readOnlyMount, false, name, flags});
            return {fd};
        }
        auto h = CreateFileW(base.c_str(), access, sharing, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return failure();
        BY_HANDLE_FILE_INFORMATION info{};
        if (int e = mutations::inspect(h, info); e || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            CloseHandle(h);
            return {e ? uint32_t(e) : uint32_t(ENOTDIR_), true};
        }
        files.emplace(fd, File{h, readable, writable, readOnlyMount, false, name, flags});
        return {fd};
    }

    Result addSocket(std::shared_ptr<GuestSocket> socket, std::shared_ptr<Necp> necp = {},
                     std::shared_ptr<LegacyQueue> queue = {}, PipeEnd pipeEnd = PipeEnd::none,
                     uint32_t pipeFlags = 0) {
        using namespace idroid::darwin;
        if (files.size() >= descriptorLimit) return {EMFILE_, true};
        uint64_t fd = 0;
        while (files.contains(fd)) ++fd;
        File file{nullptr, bool(socket), bool(socket), false, 0, {}, O_RDWR_};
        if (pipeEnd != PipeEnd::none) {
            file.readable = pipeEnd == PipeEnd::read;
            file.writable = pipeEnd == PipeEnd::write;
            file.flags = (file.readable ? O_RDONLY_ : O_WRONLY_) | pipeFlags;
            file.description->pipeEnd = pipeEnd;
            file.description->nonblocking = (pipeFlags & O_NONBLOCK_) != 0;
        }
        if (necp) {
            file.flags |= O_CLOFORK_ | O_CLOEXEC_;
            file.description->necp = std::move(necp);
        }
        file.description->socket = std::move(socket);
        file.description->queue = std::move(queue);
        files.emplace(fd, std::move(file));
        return {fd};
    }
    std::shared_ptr<GuestSocket> stream(uint64_t fd) const {
        auto it = files.find(fd);
        return it == files.end() ? nullptr : it->second.description->socket;
    }
    PipeEnd pipeEnd(uint64_t fd) const {
        auto it = files.find(fd);
        return it == files.end() ? PipeEnd::none : it->second.description->pipeEnd;
    }
    std::shared_ptr<GuestSocket> socket(uint64_t fd) const {
        return pipeEnd(fd) == PipeEnd::none ? stream(fd) : nullptr;
    }
    std::shared_ptr<Necp> necp(uint64_t fd) const {
        auto it = files.find(fd);
        return it == files.end() ? nullptr : it->second.description->necp;
    }
    std::shared_ptr<LegacyQueue> queue(uint64_t fd) const {
        auto it = files.find(fd);
        return it == files.end() ? nullptr : it->second.description->queue;
    }
    bool nonblocking(uint64_t fd) const { return files.at(fd).description->nonblocking; }

    Result changeDirectory(uint64_t fd) {
        if (!files.contains(fd)) return {idroid::darwin::EBADF_, true};
        const auto& file = files.at(fd);
        if (!(file.flags & idroid::darwin::O_DIRECTORY_)) return {idroid::darwin::ENOTDIR_, true};
        cwd = file.name;
        return {0};
    }

    Result duplicate(int fd, std::optional<unsigned> target = {}) {
        using namespace idroid::darwin;
        if (fd < 0 || !files.contains(fd)) return {EBADF_, true};
        auto& original = files.at(fd);
        if (target && *target >= descriptorLimit) return {EBADF_, true};
        if (target && *target == unsigned(fd)) return {*target};
        if (original.guardFlags & 2) return {EPERM_, true}; // GUARD_DUP
        uint64_t next = 0;
        if (target) {
            next = *target;
            if (files.contains(next)) {
                auto status = checkGuard(next, false, nullptr);
                if (status.error) return status;
                close(next, true);
            }
        } else {
            if (files.size() >= descriptorLimit) return {EMFILE_, true};
            while (files.contains(next)) ++next;
        }
        auto& copy = files.emplace(next, original).first->second;
        copy.flags &= ~(O_CLOEXEC_ | O_CLOFORK_);
        return {next};
    }

    void setGuard(uint64_t fd, uint64_t guard, uint32_t flags) {
        auto& file = files.at(fd);
        file.guard = guard;
        file.guardFlags = flags;
    }
    uint32_t descriptorFlags(uint64_t fd) const {
        auto flags = files.at(fd).flags;
        return (flags & idroid::darwin::O_CLOEXEC_ ? 1 : 0) | (flags & idroid::darwin::O_CLOFORK_ ? 2 : 0);
    }
    Result changeGuard(uint64_t fd, const uint64_t* old, uint32_t oldFlags,
                       const uint64_t* next, uint32_t newFlags, uint32_t requested) {
        using namespace idroid::darwin;
        auto& file = files.at(fd);
        if (file.guard) {
            if (!old || !oldFlags) return {EINVAL_, true};
            if (*old != file.guard || oldFlags != file.guardFlags) return {EPERM_, true};
        } else if (old || oldFlags || !next) return {EINVAL_, true};
        if (next) {
            if (!*next || !(newFlags & 2) || (newFlags & ~31u)) return {EINVAL_, true};
            if (file.guardFlags & 1) file.flags &= ~O_CLOFORK_;
            if ((newFlags & 1) || (old && (requested & 2))) file.flags |= O_CLOFORK_;
            file.flags |= O_CLOEXEC_;
            setGuard(fd, *next, newFlags);
        } else {
            if (newFlags) return {EINVAL_, true};
            file.flags &= ~(O_CLOEXEC_ | O_CLOFORK_);
            if (requested & 1) file.flags |= O_CLOEXEC_;
            if (requested & 2) file.flags |= O_CLOFORK_;
            setGuard(fd, 0, 0);
        }
        return {0};
    }
    Result checkGuard(uint64_t fd, bool writing, const uint64_t* guard) const {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        const auto& file = files.at(fd);
        // XNU GUARD_CLOSE and GUARD_WRITE. Reject a mismatch before
        // touching the handle, even if the requested write has length zero.
        if (guard ? (!file.guard || file.guard != *guard) : (file.guardFlags & (writing ? 16u : 1u)))
            return {EPERM_, true};
        return {0};
    }
    bool canSendFd(uint64_t fd) const {
        return files.contains(fd) && !(files.at(fd).guardFlags & 4); // GUARD_SOCKET_IPC
    }
    bool contains(uint64_t fd) const { return files.contains(fd); }
    // Event queues borrow this handle only for the current fd generation.
    HANDLE vnodeHandle(uint64_t fd) const {
        auto it = files.find(fd);
        return it == files.end() ? nullptr : it->second.handle;
    }
    Result lock(uint64_t fd, uint32_t command, FileLock& request) {
        auto& file = files.at(fd);
        int error = fileLocks.control(file.handle, file.readable, file.writable, command, request, mounts.cancelled);
        return {uint32_t(error), error != 0};
    }

    Result control(uint64_t fd, uint32_t cmd, uint64_t arg, std::string& path) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        auto& f = files.at(fd);
        switch (cmd) {
        case 1: return {f.description->necp || f.description->pipeEnd != PipeEnd::none ?
                            descriptorFlags(fd) : uint32_t(bool(f.flags & O_CLOEXEC_))}; // F_GETFD
        case 2: // F_SETFD
            if (f.guard && !(arg & 1)) return {EPERM_, true};
            f.flags = (f.flags & ~O_CLOEXEC_) | (arg & 1 ? O_CLOEXEC_ : 0);
            if (f.description->pipeEnd != PipeEnd::none)
                f.flags = (f.flags & ~O_CLOFORK_) | (arg & 2 ? O_CLOFORK_ : 0);
            return {0};
        case 3: // F_GETFL
            if (f.description->socket)
                return {(f.flags & O_ACCMODE_) | (nonblocking(fd) ? O_NONBLOCK_ : 0u)};
            return {f.flags & (O_ACCMODE_ | O_APPEND_ | O_NONBLOCK_ | O_EVTONLY_ | executeOnly | O_DIRECTORY_)};
        case 4: // F_SETFL
            if (!f.description->socket || (arg & ~(O_ACCMODE_ | O_NONBLOCK_))) return {EINVAL_, true};
            f.description->nonblocking = (arg & O_NONBLOCK_) != 0;
            return {0};
        case 51: case 85: return sync(fd); // F_FULLFSYNC, F_BARRIERFSYNC
        case 50: case 102: // F_GETPATH / F_GETPATH_NOFIRMLINK
            if (f.description->socket || f.description->necp || f.description->queue) return {EBADF_, true};
            if (f.name.size() >= 1024) return {ENAMETOOLONG_, true};
            path = f.name;
            return {0};
        default: return {EINVAL_, true};
        }
    }

    bool allowed(uint64_t fd, bool writing) const {
        auto it = files.find(fd);
        return it != files.end() && (writing ? it->second.writable : it->second.readable);
    }

    bool readOnlyMount(uint64_t fd) const {
        return files.contains(fd) && files.at(fd).readOnlyMount;
    }

    // Views are shared by file identity in the Windows cache manager. Map
    // from a host allocation boundary and expose just the guest subrange.
    Result sharedView(uint64_t fd, uint64_t offset, uint64_t size, bool writable,
                      std::shared_ptr<void>& out) const {
        using namespace idroid::darwin;
        const auto& file = files.at(fd);
        if (auto object = file.description->object) {
            auto pool = file.description->pool;
            BootMemory::Lock lock(*pool);
            if (!lock.owner) return {EAGAIN_, true};
            if (writable && !file.writable) return {EACCES_, true};
            if (offset > uint64_t(object->length) || size > object->length - offset) return {EINVAL_, true};
            out = {pool, pool->data + object->offset + offset};
            return {0};
        }
        if (!file.handle || (file.flags & O_DIRECTORY_)) return {ENXIO_, true};
        if (writable && (!file.writable || file.readOnlyMount || (file.guardFlags & 16)))
            return {EACCES_, true};
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file.handle, &length)) return failure();
        // Don't extend a file on mmap or expose inaccessible host pages at EOF.
        if (offset > uint64_t(length.QuadPart) || size > uint64_t(length.QuadPart) - offset)
            return {EINVAL_, true};
        SYSTEM_INFO system{};
        GetSystemInfo(&system);
        uint64_t skip = offset % system.dwAllocationGranularity;
        auto aligned = offset - skip;
        auto section = CreateFileMappingW(file.handle, nullptr, writable ? PAGE_READWRITE : PAGE_READONLY,
                                          0, 0, nullptr);
        if (!section) return failure();
        auto view = MapViewOfFile(section, writable ? FILE_MAP_WRITE : FILE_MAP_READ,
                                  DWORD(aligned >> 32), DWORD(aligned), size_t(skip + size));
        auto status = view ? Result{0} : failure();
        CloseHandle(section);
        if (view) out = std::shared_ptr<void>(std::shared_ptr<void>(view, UnmapViewOfFile),
                                             static_cast<uint8_t*>(view) + skip);
        return status;
    }

    // Keep the original file object after close(), rename or descriptor
    // reuse. A reopened handle has a cursor independent of guest reads.
    struct Media {
        HANDLE handle = INVALID_HANDLE_VALUE;
        std::string_view contents{};
        uint64_t base, offset;
        Media(uint64_t base, uint64_t offset) : base(base), offset(offset) {}
        Media(const Media&) = delete;
        Media& operator=(const Media&) = delete;
        ~Media() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }

        DWORD readPage(uint64_t address, void* page) const {
            if (!contents.empty()) return readContents(contents, offset + (address - base), page, DWORD(idroid::vm::kPage));
            LARGE_INTEGER position{};
            position.QuadPart = offset + (address - base);
            DWORD count = 0;
            // MAP_RESILIENT_MEDIA supplies zeroes for a failed page or EOF.
            if (!SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) ||
                !ReadFile(handle, page, DWORD(idroid::vm::kPage), &count, nullptr)) return 0;
            return count;
        }
    };

    Result openMedia(uint64_t fd, uint64_t base, uint64_t offset, uint64_t size,
                     std::shared_ptr<Media>& out) const {
        using namespace idroid::darwin;
        if (!allowed(fd, false) || !readOnlyMount(fd)) return {EBADF_, true};
        if (files.at(fd).flags & O_DIRECTORY_) return {EISDIR_, true};
        if (offset > INT64_MAX || size > INT64_MAX - offset) return {EINVAL_, true};
        auto media = std::make_shared<Media>(base, offset);
        if (!files.at(fd).contents.empty()) {
            media->contents = files.at(fd).contents;
            out = std::move(media);
            return {0};
        }
        media->handle = ReOpenFile(files.at(fd).handle, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                   FILE_FLAG_RANDOM_ACCESS);
        if (media->handle == INVALID_HANDLE_VALUE) return failure();
        out = std::move(media);
        return {0};
    }

    void registerCode(uint64_t fd, uint64_t start, uint64_t length) {
        auto& f = *files.at(fd).description;
        f.signedStart = start;
        f.signedLength = length;
    }
    bool registeredCode(uint64_t fd, uint64_t start) const {
        auto& f = *files.at(fd).description;
        return f.signedLength && start == f.signedStart;
    }
    bool allowsCodeRange(uint64_t fd, uint64_t offset, uint64_t length) const {
        if (!files.at(fd).contents.empty()) return false;
        auto& f = *files.at(fd).description;
        if (!f.signedLength) return true; // also used for unsigned development images
        return offset >= f.signedStart && length <= f.signedLength &&
               offset - f.signedStart <= f.signedLength - length;
    }

    bool console(uint64_t fd) const { return files.at(fd).console; }
    bool standardOutput(uint64_t fd) const { return files.at(fd).console == 1; }
    std::string_view guestPath(uint64_t fd) const { return files.at(fd).name; }
    std::string_view leafName(uint64_t fd) const {
        auto name = guestPath(fd);
        if (name == "/") return name;
        return name.substr(name.find_last_of('/') + 1);
    }
    bool device(uint64_t fd) const {
        const auto& file = files.at(fd);
        return !file.handle && !file.virtualDirectory() && file.contents.empty() && !file.description->socket;
    }

    uint32_t volumeType(uint64_t fd) const { return volumeType(volumeRoot(guestPath(fd))); }

    Result volume(uint64_t fd, uint32_t uid, VolumeInfo& out) const {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        const auto& file = files.at(fd);
        if (device(fd) || file.description->socket || !file.contents.empty()) return {ENOTSUP_, true};
        auto root = volumeRoot(file.name);
        HANDLE h = file.handle;
        if (file.virtualDirectory()) {
            // A standalone executable represents the virtual /App directory.
            h = CreateFileW(mounts.executable.c_str(), FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) return failure();
        }
        auto error = volumeInfo(h, root, file.readOnlyMount, file.readOnlyMount ? 0 : uid, out);
        // System Mode projects the APFS system and data volumes. Libinfo uses
        // this type to select the device-tree fstab provider. Keep the
        // backing volume's capacity and the mount's actual access flags.
        if (!error && volumeType(root) == apfsVolumeType) {
            out.f_fsid[0] = int32_t(guestDevice(uint32_t(out.f_fsid[0]), file.name));
            out.f_type = out.f_fsid[1] = apfsVolumeType;
            std::memset(out.f_fstypename, 0, sizeof out.f_fstypename);
            std::memcpy(out.f_fstypename, "apfs", 4);
        }
        if (file.virtualDirectory()) CloseHandle(h);
        return {uint32_t(error), error != 0};
    }

    Result listExtendedAttributes(uint64_t fd) const {
        using namespace idroid::darwin;
        auto it = files.find(fd);
        if (it == files.end()) return {EBADF_, true};
        const auto& description = *it->second.description;
        if (description.socket || description.necp || description.queue || description.pipeEnd != PipeEnd::none)
            return {EINVAL_, true};
        // NT streams and metadata are outside the guest VFS.
        return {ENOTSUP_, true};
    }

    Result stat(uint64_t fd, idroid::darwin::stat64_& out) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        auto h = files.at(fd).handle;
        if (!h) {
            out = {};
            if (auto object = files.at(fd).description->object) {
                out.mode = uint16_t(object->mode);
                out.uid = object->uid;
                out.gid = object->gid;
                out.size = InterlockedCompareExchange(&object->length, 0, 0);
            } else if (pipeEnd(fd) != PipeEnd::none) {
                out.mode = 0010660; // S_IFIFO
            } else if (files.at(fd).description->socket) {
                out.mode = 0140666;
                out.nlink = 1;
            } else if (!files.at(fd).contents.empty()) {
                out.mode = 0100444;
                out.ino = files.at(fd).contents == hosts ? hostsId.second : passwdId.second;
                out.nlink = 1;
                out.size = int64_t(files.at(fd).contents.size());
                out.blocks = (out.size + 511) / 512;
            } else if (files.at(fd).virtualDirectory()) {
                out.mode = 0040555;
                out.ino = appDirectory.second;
                out.nlink = 2;
            } else if (auto inode = randomInode(files.at(fd).name)) {
                out.mode = 0020444;
                out.ino = inode;
                out.rdev = int32_t(inode);
                out.nlink = 1;
            } else {
                out.mode = 0020666;
                out.ino = console(fd) ? 2 : 1;
                out.nlink = 1;
            }
            out.blksize = int32_t(idroid::vm::kPage);
            return {0};
        }
        FILE_BASIC_INFO basic{};
        FILE_STANDARD_INFO standard{};
        FILE_ID_INFO id{};
        if (!GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof basic) ||
            !GetFileInformationByHandleEx(h, FileStandardInfo, &standard, sizeof standard) ||
            !GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof id)) return failure();
        auto convert = [](LARGE_INTEGER time) -> timespec_ {
            constexpr int64_t epoch = 11644473600, perSecond = 10000000;
            return {time.QuadPart / perSecond - epoch, time.QuadPart % perSecond * 100};
        };
        out = {};
        out.dev = int32_t(guestDevice(uint32_t(id.VolumeSerialNumber), files.at(fd).name));
        std::memcpy(&out.ino, id.FileId.Identifier, sizeof out.ino);
        out.mode = standard.Directory ? 0040555 : 0100444;
        // Windows extraction loses POSIX execute bits. Identify runnable
        // thin binaries on the immutable system mount. The launch path
        // still validates the full image, signature and launch constraints.
        if (!standard.Directory && readOnlyMount(fd) && mounts.systemMode() && standard.EndOfFile.QuadPart >= 32) {
            using namespace idroid::macho;
            auto input = ReOpenFile(h, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, 0);
            if (input != INVALID_HANDLE_VALUE) {
                uint8_t bytes[kHeaderSize];
                DWORD read = 0;
                if (ReadFile(input, bytes, sizeof bytes, &read, nullptr) && read == sizeof bytes) {
                    auto header = parse_header(bytes);
                    if (header.magic == kMagic64 && header.cputype == kCpuTypeArm64 &&
                        header.filetype == a64::MH_EXECUTE &&
                        commands_in_file(header.sizeofcmds, uint64_t(standard.EndOfFile.QuadPart)))
                        out.mode |= 0111;
                }
                CloseHandle(input);
            }
        }
        if (!readOnlyMount(fd) && !(basic.FileAttributes & FILE_ATTRIBUTE_READONLY)) out.mode |= 0200;
        out.nlink = uint16_t(standard.NumberOfLinks);
        out.size = standard.EndOfFile.QuadPart;
        out.blocks = standard.AllocationSize.QuadPart / 512;
        out.blksize = int32_t(idroid::vm::kPage);
        out.atime = convert(basic.LastAccessTime);
        out.mtime = convert(basic.LastWriteTime);
        out.ctime = convert(basic.ChangeTime);
        out.birthtime = convert(basic.CreationTime);
        return {0};
    }

    Result transfer(uint64_t fd, bool writing, void* data, DWORD length) {
        auto& file = files.at(fd);
        if (file.flags & idroid::darwin::O_DIRECTORY_) return {idroid::darwin::EISDIR_, true};
        if (!file.contents.empty()) {
            if (writing) return {idroid::darwin::EBADF_, true};
            auto& cursor = file.description->cursor;
            auto count = readContents(file.contents, cursor, data, length);
            cursor += count;
            return {count};
        }
        auto h = file.handle;
        if (!h) {
            if (randomInode(file.name)) {
                using namespace idroid::darwin;
                if (!file.readable || writing) return {EBADF_, true};
                if (length && !randomBytes(data, length)) return {EIO_, true};
                return {length};
            }
            return {writing ? length : 0};
        }
        DWORD count = 0;
        bool ok = writing ? WriteFile(h, data, length, &count, nullptr) :
                            ReadFile(h, data, length, &count, nullptr);
        return ok ? Result{count} : failure();
    }

    // XNU bsd/sys/dirent_private.h reserves the last word of large buffers.
    static constexpr size_t directoryFlagsSize(size_t capacity) {
        return capacity >= 1024 ? sizeof(uint32_t) : 0;
    }

    Result entries(uint64_t fd, std::span<uint8_t> data, uint64_t& base) {
        using namespace idroid::darwin;
        if (!allowed(fd, false)) return {EBADF_, true};
        auto& file = files.at(fd);
        if (!(file.flags & O_DIRECTORY_)) return {ENOTDIR_, true};
        auto& dir = file.description->directory;
        base = dir.position;
        auto tail = directoryFlagsSize(data.size());
        auto capacity = data.size() - tail;
        size_t used = 0;
        // Darwin dirent64, following iDroid kernel/bsd_fd.cpp. The offset
        // is an opaque cookie for the next visible entry, not a byte count.
        auto emit = [&](uint64_t ino, std::string_view name, bool directory) {
            auto length = name.size();
            size_t size = (21 + length + 1 + 7) & ~size_t(7);
            if (size > capacity - used || size > UINT16_MAX) return false;
            auto out = data.data() + used;
            uint16_t recordSize = uint16_t(size), nameSize = uint16_t(length);
            ++dir.position;
            std::memcpy(out, &ino, 8);
            std::memcpy(out + 8, &dir.position, 8);
            std::memcpy(out + 16, &recordSize, 2);
            std::memcpy(out + 18, &nameSize, 2);
            out[20] = directory ? 4 : 8;
            std::memcpy(out + 21, name.data(), length);
            std::memset(out + 21 + length, 0, size - 21 - length);
            used += size;
            return true;
        };
        auto result = enumerate(fd, used, emit);
        if (tail && !result.error) {
            uint32_t flags = dir.eof ? 1 : 0;
            std::memcpy(data.data() + capacity, &flags, tail);
        }
        return result;
    }

    // Both directory syscalls share the open description's cursor. The
    // emitter advances position only after consuming the current entry.
    template<class Emit>
    Result enumerate(uint64_t fd, size_t& used, Emit emit) {
        using namespace idroid::darwin;
        auto& file = files.at(fd);
        auto& dir = file.description->directory;
        while (!dir.eof) {
            if (file.virtualDirectory()) {
                std::string_view names[] = {".", "..", std::string_view(mounts.executableName).substr(Mounts::app.size())};
                if (dir.position >= std::size(names)) {
                    dir.eof = true;
                    break;
                }
                bool dot = dir.position < 2;
                if (!emit(dot ? appDirectory.second : executableInode, names[dir.position], dot)) {
                    if (!used) return {EINVAL_, true};
                    break;
                }
                continue;
            }
            if (dir.offset == dir.batch.size() * sizeof(uint64_t)) {
                auto query = dir.batch.empty() ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo;
                constexpr DWORD batchBytes = 16 * 1024;
                dir.batch.resize(batchBytes / sizeof(uint64_t));
                if (!GetFileInformationByHandleEx(file.handle, query, dir.batch.data(), batchBytes)) {
                    if (GetLastError() != ERROR_NO_MORE_FILES) {
                        auto error = failure();
                        if (query == FileIdBothDirectoryRestartInfo) dir.batch.clear();
                        if (!used) return error;
                        break;
                    }
                    dir.eof = true;
                    break;
                }
                dir.offset = 0;
            }
            const auto bytes = std::span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(dir.batch.data()), dir.batch.size() * sizeof(uint64_t));
            const auto record = bytes.subspan(dir.offset);
            constexpr size_t header = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
            if (record.size() < header) return {EIO_, true};
            FILE_ID_BOTH_DIR_INFO entry{};
            std::memcpy(&entry, record.data(), header);
            size_t step = entry.NextEntryOffset ? entry.NextEntryOffset : record.size();
            if (step < header || step > record.size() || entry.FileNameLength > step - header ||
                entry.FileNameLength % sizeof(wchar_t)) return {EIO_, true};
            if ((entry.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || dir.skip) {
                if (!(entry.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) --dir.skip;
                dir.offset += step;
                continue;
            }
            char name[1024]; // Darwin __DARWIN_MAXPATHLEN
            int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                reinterpret_cast<const wchar_t*>(record.data() + header),
                int(entry.FileNameLength / sizeof(wchar_t)), name, sizeof name - 1, nullptr, nullptr);
            if (!length) {
                if (!used) return {EIO_, true};
                break;
            }
            uint64_t ino = uint64_t(entry.FileId.QuadPart);
            if (std::string_view(name, length) == ".." &&
                (file.name == "/" || file.name == "/App" || file.name == dataRoot() || file.name == "/Runtime")) {
                // Never report the inode of the host directory above a mount.
                FILE_ID_INFO self{};
                if (!GetFileInformationByHandleEx(file.handle, FileIdInfo, &self, sizeof self)) return failure();
                std::memcpy(&ino, self.FileId.Identifier, sizeof ino);
            }
            if (!emit(ino, std::string_view(name, length), entry.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                if (!used) return {EINVAL_, true};
                break;
            }
            dir.offset += step;
        }
        return {used};
    }

    template<class Emit>
    Result bulkEntries(uint64_t fd, size_t& used, Emit emit) {
        using namespace idroid::darwin;
        if (!allowed(fd, false)) return {EBADF_, true};
        auto& file = files.at(fd);
        if (!(file.flags & O_DIRECTORY_)) return {ENOTDIR_, true};
        return enumerate(fd, used, [&](uint64_t, std::string_view leaf, bool) {
            if (leaf != "." && leaf != ".." && !emit(leaf)) return false;
            ++file.description->directory.position;
            return true;
        });
    }

    Result seek(uint64_t fd, int64_t offset, uint64_t origin) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        if (origin > 2) return {EINVAL_, true};
        if (stream(fd) || necp(fd) || queue(fd)) return {ESPIPE_, true};
        if (device(fd)) return {0};
        auto& file = files.at(fd);
        if (!file.contents.empty()) {
            auto& cursor = file.description->cursor;
            int64_t base = origin == FILE_CURRENT ? int64_t(cursor) :
                           origin == FILE_END ? int64_t(file.contents.size()) : 0;
            if (offset < -base) return {EINVAL_, true};
            if (offset > INT64_MAX - base) return {EOVERFLOW_, true};
            cursor = uint64_t(base + offset);
            return {cursor};
        }
        if (file.flags & O_DIRECTORY_) {
            auto& dir = file.description->directory;
            if (origin == FILE_CURRENT && !offset) return {dir.position};
            if (origin != FILE_BEGIN || offset < 0) return {EINVAL_, true};
            // Directory handles have no SetFilePointerEx cursor. Restart the
            // next query and skip to the requested visible-entry cookie.
            dir = {};
            dir.position = dir.skip = uint64_t(offset);
            return {dir.position};
        }
        LARGE_INTEGER distance{}, pos{};
        distance.QuadPart = offset;
        if (!SetFilePointerEx(files.at(fd).handle, distance, &pos, DWORD(origin))) return failure();
        return {uint64_t(pos.QuadPart)};
    }

    Result sync(uint64_t fd) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        auto& file = files.at(fd);
        if (!file.handle || (file.flags & O_DIRECTORY_)) return {EINVAL_, true};
        if (!file.writable) return {EBADF_, true};
        return FlushFileBuffers(file.handle) ? Result{0} : failure();
    }

    Result truncate(uint64_t fd, uint64_t length) {
        using namespace idroid::darwin;
        if (!allowed(fd, true)) return {EBADF_, true};
        auto& file = files.at(fd);
        if (auto object = file.description->object) {
            auto& pool = *file.description->pool;
            BootMemory::Lock lock(pool);
            if (!lock.owner) return {EAGAIN_, true};
            if (object->length || !length) return {EINVAL_, true};
            if (length > BootMemory::capacity - pool.used) return {ENOSPC_, true};
            auto rounded = (length + idroid::vm::kPage - 1) & ~(idroid::vm::kPage - 1);
            object->offset = pool.used;
            pool.used += uint32_t(rounded);
            InterlockedExchange(&object->length, LONG(rounded));
            return {0};
        }
        if (!file.handle || length > INT64_MAX) return {EINVAL_, true};
        FILE_END_OF_FILE_INFO end{};
        end.EndOfFile.QuadPart = int64_t(length);
        return SetFileInformationByHandle(file.handle, FileEndOfFileInfo, &end, sizeof end)
            ? Result{0} : failure();
    }

    // Guest syscalls run serially. Preserve the cursor across positional
    // reads and writes, even after a short transfer or a Windows error.
    Result transferAt(uint64_t fd, bool writing, uint64_t offset, void* data, DWORD count) {
        using namespace idroid::darwin;
        if (!allowed(fd, writing)) return {EBADF_, true};
        if (offset > INT64_MAX || count > INT64_MAX - offset) return {EINVAL_, true};
        auto saved = seek(fd, 0, FILE_CURRENT);
        if (saved.error) return saved;
        auto start = seek(fd, int64_t(offset), FILE_BEGIN);
        if (start.error) return start;
        auto result = transfer(fd, writing, data, count);
        auto restore = seek(fd, int64_t(saved.value), FILE_BEGIN);
        return restore.error ? restore : result;
    }

    Result readAt(uint64_t fd, uint64_t offset, void* dest, DWORD count) {
        return transferAt(fd, false, offset, dest, count);
    }

    Result close(uint64_t fd, bool guest = false) {
        if (!files.contains(fd)) return {idroid::darwin::EBADF_, true};
        auto file = files.extract(fd);
        ++generations.at(fd);
        // Internal metadata probes never count as a guest close(2).
        bool last = file.mapped().description.use_count() == 1;
        if (guest) fileLocks.close(file.mapped().handle, last);
        return !last || !file.mapped().handle || CloseHandle(file.mapped().handle) ? Result{0} : failure();
    }
};
} // namespace iuwp
