#pragma once
#include "display.hpp"
#include "kernel/darwin.h"
#include "kernel/path.h"
#include "kernel/vm.h"
#include <algorithm>
#include <cstring>
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <filesystem>
#include <map>
#include <string>

namespace iuwp {
struct Result {
    uint64_t value;
    bool error = false;
};

struct Mounts {
    std::filesystem::path home;
    std::filesystem::path bundle;
    std::string* output = nullptr;
    std::filesystem::path sysroot;
    std::filesystem::path executable, interpreter;
    std::filesystem::path cache;
    std::string cacheName, executableName;
    Display display;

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
};

class Files {
    struct File {
        HANDLE handle;
        bool readable, writable, readOnlyMount, console = false;
        std::string name{};
        uint32_t flags = 0;
        uint64_t signedStart = 0, signedLength = 0;
    };
    std::map<uint64_t, File> files{
        {0, {nullptr, true, false, false, false, "/dev/null"}},
        {1, {nullptr, false, true, false, true, "/dev/console", idroid::darwin::O_WRONLY_}},
        {2, {nullptr, false, true, false, true, "/dev/console", idroid::darwin::O_WRONLY_}}
    };
    Mounts mounts;
    using FileId = std::pair<uint32_t, uint64_t>;
    std::map<FileId, std::string> known;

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
    ~Files() { for (auto& [fd, file] : files) if (file.handle) CloseHandle(file.handle); }
    void mount(const Mounts& paths) { mounts = paths; }
    bool hasHome() const { return !mounts.home.empty(); }

    FileId remember(const std::filesystem::path& file, const std::string& guest) {
        auto info = identity(file);
        FileId id{uint32_t(info.VolumeSerialNumber), 0};
        std::memcpy(&id.second, info.FileId.Identifier, sizeof id.second);
        if (guest.starts_with('/')) known[id] = guest;
        return id;
    }
    const std::string* pathFor(uint32_t device, uint64_t inode) const {
        auto it = known.find({device, inode});
        return it == known.end() ? nullptr : &it->second;
    }

    Result open(std::string_view path, uint32_t flags, bool metadata = false,
                int32_t dir = idroid::darwin::AT_FDCWD_) {
        using namespace idroid::darwin;
        if (path.empty()) return {ENOENT_, true};
        std::string name;
        if (!path.starts_with('/')) {
            if (dir != AT_FDCWD_) {
                if (dir < 0 || !files.contains(dir)) return {EBADF_, true};
                auto& file = files.at(dir);
                if (!(file.flags & O_DIRECTORY_)) return {ENOTDIR_, true};
                name = file.name;
            } else name = mounts.home.empty() ? "/" : "/Data";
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
        if (used > 1 && name.back() == '/') {
            flags |= O_DIRECTORY_;
            name.pop_back();
        }
        path = name;
        if (files.size() >= 256) return {EMFILE_, true};
        auto mode = flags & O_ACCMODE_;
        if (mode == O_ACCMODE_ || (flags & ~(O_ACCMODE_ | O_CREAT_ | O_EXCL_ | O_TRUNC_ |
            O_APPEND_ | O_NONBLOCK_ | O_CLOEXEC_ | O_NOCTTY_ | O_NOFOLLOW_ | O_NOFOLLOW_ANY_ | O_DIRECTORY_))) return {EINVAL_, true};
        bool writable = mode != O_RDONLY_, readable = mode != O_WRONLY_;
        if (!writable && (flags & O_TRUNC_)) return {EINVAL_, true};
        uint64_t fd = 0;
        while (files.contains(fd)) ++fd;
        if (path == "/dev/null") {
            if (flags & O_DIRECTORY_) return {ENOTDIR_, true};
            if ((flags & O_CREAT_) && (flags & O_EXCL_)) return {EEXIST_, true};
            files.emplace(fd, File{nullptr, readable, writable, false, false, name, flags});
            return {fd};
        }
        auto base = mounts.home;
        bool readOnlyMount = false;
        if (path == "/App" || path.starts_with(Mounts::app)) {
            readOnlyMount = true;
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            base = mounts.bundle;
            if (base.empty() && !mounts.executable.empty() && path == mounts.executableName)
                base = mounts.executable.parent_path();
            path.remove_prefix(std::min(path.size(), Mounts::app.size()));
        } else if (path == "/Data" || path.starts_with(Mounts::data)) {
            path.remove_prefix(std::min(path.size(), Mounts::data.size()));
        } else if (path.starts_with('/')) {
            readOnlyMount = true;
            if (mounts.sysroot.empty()) return {EACCES_, true};
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            base = mounts.sysroot;
            path.remove_prefix(1);
        }
        std::wstring host;
        if (base.empty()) return {ENOENT_, true};
        if (path.empty()) {
            if (writable || (flags & O_CREAT_)) return {EISDIR_, true};
            flags |= O_DIRECTORY_;
            host = base.native();
        } else if (auto error = Mounts::resolve(base, path, host)) return {error, true};
        DWORD access = readable ? GENERIC_READ : 0;
        if (writable) access |= flags & O_APPEND_ ? FILE_APPEND_DATA : GENERIC_WRITE;
        if (metadata) access = FILE_READ_ATTRIBUTES;
        if ((flags & O_DIRECTORY_) && (writable || (flags & O_CREAT_))) return {EISDIR_, true};
        DWORD disposition = flags & O_TRUNC_ ? TRUNCATE_EXISTING : OPEN_EXISTING;
        if (flags & O_CREAT_) disposition = flags & O_EXCL_ ? CREATE_NEW :
                                          flags & O_TRUNC_ ? CREATE_ALWAYS : OPEN_ALWAYS;
        DWORD attributes = FILE_FLAG_OPEN_REPARSE_POINT;
        if (metadata || (flags & O_DIRECTORY_)) attributes |= FILE_FLAG_BACKUP_SEMANTICS;
        // Keep the bytes of a validated image stable for the life of this descriptor.
        auto sharing = FILE_SHARE_READ | FILE_SHARE_DELETE | (readOnlyMount && !metadata ? 0 : FILE_SHARE_WRITE);
        auto h = CreateFileW(host.c_str(), access, sharing,
                             nullptr, disposition, attributes, nullptr);
        if (h == INVALID_HANDLE_VALUE) return failure();
        if (flags & O_DIRECTORY_) {
            FILE_STANDARD_INFO info{};
            if (!GetFileInformationByHandleEx(h, FileStandardInfo, &info, sizeof info) || !info.Directory) {
                CloseHandle(h);
                return {ENOTDIR_, true};
            }
        }
        files.emplace(fd, File{h, readable, writable, readOnlyMount, false, name, flags});
        return {fd};
    }

    Result control(uint64_t fd, uint32_t cmd, uint64_t arg, std::string& path) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        auto& f = files.at(fd);
        switch (cmd) {
        case 1: return {bool(f.flags & O_CLOEXEC_)}; // F_GETFD
        case 2: // F_SETFD
            f.flags = (f.flags & ~O_CLOEXEC_) | (arg & 1 ? O_CLOEXEC_ : 0);
            return {0};
        case 3: return {f.flags & (O_ACCMODE_ | O_APPEND_ | O_NONBLOCK_)}; // F_GETFL
        case 50: case 102: // F_GETPATH / F_GETPATH_NOFIRMLINK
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

    void registerCode(uint64_t fd, uint64_t start, uint64_t length) {
        auto& f = files.at(fd);
        f.signedStart = start;
        f.signedLength = length;
    }
    bool registeredCode(uint64_t fd, uint64_t start) const {
        auto& f = files.at(fd);
        return f.signedLength && start == f.signedStart;
    }
    bool allowsCodeRange(uint64_t fd, uint64_t offset, uint64_t length) const {
        auto& f = files.at(fd);
        if (!f.signedLength) return true; // also used for unsigned development images
        return offset >= f.signedStart && length <= f.signedLength &&
               offset - f.signedStart <= f.signedLength - length;
    }

    bool console(uint64_t fd) const { return files.at(fd).console; }
    bool device(uint64_t fd) const { return !files.at(fd).handle; }

    Result stat(uint64_t fd, idroid::darwin::stat64_& out) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        auto h = files.at(fd).handle;
        if (!h) {
            out = {};
            out.mode = 0020666;
            out.ino = console(fd) ? 2 : 1;
            out.nlink = 1;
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
        out.dev = int32_t(id.VolumeSerialNumber);
        std::memcpy(&out.ino, id.FileId.Identifier, sizeof out.ino);
        out.mode = standard.Directory ? 0040555 : 0100444;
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
        auto h = files.at(fd).handle;
        if (!h) return {writing ? length : 0};
        DWORD count = 0;
        bool ok = writing ? WriteFile(h, data, length, &count, nullptr) :
                            ReadFile(h, data, length, &count, nullptr);
        return ok ? Result{count} : failure();
    }

    Result seek(uint64_t fd, int64_t offset, uint64_t origin) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        if (origin > 2) return {EINVAL_, true};
        if (device(fd)) return {0};
        LARGE_INTEGER distance{}, pos{};
        distance.QuadPart = offset;
        if (!SetFilePointerEx(files.at(fd).handle, distance, &pos, DWORD(origin))) return failure();
        return {uint64_t(pos.QuadPart)};
    }

    // Guest syscalls run serially. Preserve the file position even on a short
    // read or a Windows error.
    Result readAt(uint64_t fd, uint64_t offset, void* dest, DWORD count) {
        using namespace idroid::darwin;
        if (!allowed(fd, false)) return {EBADF_, true};
        if (offset > INT64_MAX || count > INT64_MAX - offset) return {EINVAL_, true};
        auto saved = seek(fd, 0, FILE_CURRENT);
        if (saved.error) return saved;
        auto start = seek(fd, int64_t(offset), FILE_BEGIN);
        if (start.error) return start;
        auto result = transfer(fd, false, dest, count);
        auto restore = seek(fd, int64_t(saved.value), FILE_BEGIN);
        return restore.error ? restore : result;
    }

    Result close(uint64_t fd) {
        if (!files.contains(fd)) return {idroid::darwin::EBADF_, true};
        auto file = files.extract(fd);
        return !file.mapped().handle || CloseHandle(file.mapped().handle) ? Result{0} : failure();
    }
};
} // namespace iuwp
