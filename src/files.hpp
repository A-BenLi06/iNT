#pragma once
#include "kernel/darwin.h"
#include "kernel/path.h"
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
    struct File { HANDLE handle; bool readable, writable; };
    std::map<uint64_t, File> files;
    Mounts mounts;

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
    Files() = default;
    Files(const Files&) = delete;
    Files& operator=(const Files&) = delete;
    ~Files() { for (auto& [fd, file] : files) CloseHandle(file.handle); }
    void mount(const Mounts& paths) { mounts = paths; }

    Result open(std::string_view path, uint32_t flags) {
        using namespace idroid::darwin;
        if (path.empty()) return {ENOENT_, true};
        if (files.size() >= 256) return {EMFILE_, true};
        auto mode = flags & O_ACCMODE_;
        if (mode == O_ACCMODE_ || (flags & ~(O_ACCMODE_ | O_CREAT_ | O_EXCL_ | O_TRUNC_ |
            O_APPEND_ | O_CLOEXEC_ | O_NOFOLLOW_))) return {EINVAL_, true};
        bool writable = mode != O_RDONLY_, readable = mode != O_WRONLY_;
        if (!writable && (flags & O_TRUNC_)) return {EINVAL_, true};
        auto base = mounts.home;
        if (path.starts_with(Mounts::app)) {
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            base = mounts.bundle;
            path.remove_prefix(Mounts::app.size());
        } else if (path.starts_with(Mounts::data)) {
            path.remove_prefix(Mounts::data.size());
        } else if (path.starts_with('/')) {
            if (mounts.sysroot.empty()) return {EACCES_, true};
            if (writable || (flags & O_CREAT_)) return {EROFS_, true};
            base = mounts.sysroot;
            path.remove_prefix(1);
        }
        std::wstring host;
        if (auto error = Mounts::resolve(base, path, host)) return {error, true};
        DWORD access = readable ? GENERIC_READ : 0;
        if (writable) access |= flags & O_APPEND_ ? FILE_APPEND_DATA : GENERIC_WRITE;
        DWORD disposition = flags & O_TRUNC_ ? TRUNCATE_EXISTING : OPEN_EXISTING;
        if (flags & O_CREAT_) disposition = flags & O_EXCL_ ? CREATE_NEW :
                                          flags & O_TRUNC_ ? CREATE_ALWAYS : OPEN_ALWAYS;
        auto h = CreateFileW(host.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, disposition, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (h == INVALID_HANDLE_VALUE) return failure();
        uint64_t fd = 3;
        while (files.contains(fd)) ++fd;
        files.emplace(fd, File{h, readable, writable});
        return {fd};
    }

    bool allowed(uint64_t fd, bool writing) const {
        auto it = files.find(fd);
        return it != files.end() && (writing ? it->second.writable : it->second.readable);
    }

    Result transfer(uint64_t fd, bool writing, void* data, DWORD length) {
        auto h = files.at(fd).handle;
        DWORD count = 0;
        bool ok = writing ? WriteFile(h, data, length, &count, nullptr) :
                            ReadFile(h, data, length, &count, nullptr);
        return ok ? Result{count} : failure();
    }

    Result seek(uint64_t fd, int64_t offset, uint64_t origin) {
        using namespace idroid::darwin;
        if (!files.contains(fd)) return {EBADF_, true};
        if (origin > 2) return {EINVAL_, true};
        LARGE_INTEGER distance{}, pos{};
        distance.QuadPart = offset;
        if (!SetFilePointerEx(files.at(fd).handle, distance, &pos, DWORD(origin))) return failure();
        return {uint64_t(pos.QuadPart)};
    }

    Result close(uint64_t fd) {
        if (!files.contains(fd)) return {idroid::darwin::EBADF_, true};
        auto file = files.extract(fd);
        return CloseHandle(file.mapped().handle) ? Result{0} : failure();
    }
};
} // namespace iuwp
