// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "inbox.hpp"
#include "kernel/darwin.h"
#include "kernel/path.h"
#include <cstring>
#include <map>

namespace iuwp {
namespace mutations {
using namespace idroid::darwin;

// MinGW's FILE_INFORMATION_CLASS predates FileRenameInformationEx (65).
// Use the native 32-bit ABI so the value is not outside that C++ enum.
extern "C" NTSTATUS NTAPI setFileInformation(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG)
        __asm__("NtSetInformationFile");
inline constexpr ULONG renameInformationEx = 65;

inline int error(DWORD code = GetLastError()) {
    switch (code) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return ENOENT_;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return EEXIST_;
    case ERROR_DIRECTORY: return ENOTDIR_;
    case ERROR_DIR_NOT_EMPTY: return ENOTEMPTY_;
    case ERROR_NOT_SAME_DEVICE: return EXDEV_;
    case ERROR_SHARING_VIOLATION: case ERROR_ACCESS_DENIED: case ERROR_LOCK_VIOLATION: return EACCES_;
    case ERROR_REPARSE_POINT_ENCOUNTERED: case ERROR_CANT_RESOLVE_FILENAME: return ELOOP_;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return ENOSPC_;
    case ERROR_FILENAME_EXCED_RANGE: return ENAMETOOLONG_;
    case ERROR_WRITE_PROTECT: return EROFS_;
    case ERROR_INVALID_NAME: case ERROR_INVALID_PARAMETER: return EINVAL_;
    case ERROR_NOT_SUPPORTED: return ENOTSUP_;
    default: return EIO_;
    }
}

// DOS devices are reserved even before an extension. Also reject the
// superscript digits that Windows recognizes as serial/parallel ports.
inline bool device(std::wstring_view name) {
    std::wstring stem(name.substr(0, name.find(L'.')));
    while (stem.ends_with(L' ')) stem.pop_back();
    for (auto& c : stem) if (c >= L'a' && c <= L'z') c -= L'a' - L'A';
    if (stem == L"CON" || stem == L"NUL" || stem == L"PRN" || stem == L"AUX" ||
        stem == L"CONIN$" || stem == L"CONOUT$" || stem == L"CLOCK$") return true;
    return stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
        std::wstring_view(L"0123456789¹²³").find(stem[3]) != name.npos;
}

inline int inspect(HANDLE handle, BY_HANDLE_FILE_INFORMATION& info) {
    if (GetFileType(handle) != FILE_TYPE_DISK) return EACCES_;
    if (!GetFileInformationByHandle(handle, &info)) return error();
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return ELOOP_;
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && info.nNumberOfLinks != 1) return EACCES_;
    return 0;
}

// Only non-destructive opens are allowed before inspecting the chosen
// object. Callers can truncate or rename the validated handle afterwards.
inline int open(HANDLE parent, std::wstring_view name, DWORD access, ULONG disposition,
                ULONG options, DWORD share, HANDLE& result, BY_HANDLE_FILE_INFORMATION& info) {
    if (!parent || !inbox::component(name) || device(name)) return EACCES_;
    if (disposition != FILE_OPEN && disposition != FILE_OPEN_IF && disposition != FILE_CREATE) return EINVAL_;
    if (options && options != FILE_DIRECTORY_FILE && options != FILE_NON_DIRECTORY_FILE) return EINVAL_;
    USHORT bytes = USHORT(name.size() * sizeof(wchar_t));
    UNICODE_STRING part{bytes, bytes, const_cast<PWSTR>(name.data())};
    OBJECT_ATTRIBUTES attrs{};
    InitializeObjectAttributes(&attrs, &part, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, parent, nullptr);
    IO_STATUS_BLOCK status{};
    HANDLE handle = nullptr;
    auto rc = NtCreateFile(&handle, access | FILE_READ_ATTRIBUTES | SYNCHRONIZE, &attrs, &status, nullptr,
        FILE_ATTRIBUTE_NORMAL, share, disposition, options | FILE_OPEN_REPARSE_POINT |
        FILE_SYNCHRONOUS_IO_NONALERT, nullptr, 0);
    // RtlNtStatusToDosError collapses STATUS_FILE_IS_A_DIRECTORY into
    // ERROR_ACCESS_DENIED, losing Darwin's distinction between the two.
    if (rc == NTSTATUS(0xC00000BA)) return EISDIR_;
    if (!NT_SUCCESS(rc)) return error(RtlNtStatusToDosError(rc));
    if (int e = inspect(handle, info)) {
        CloseHandle(handle);
        return e;
    }
    result = handle;
    return 0;
}

// A read-only mount can keep its validated host ancestry pinned for
// the lifetime of this process. Only mount paths are keys, never names
// supplied by guest code. Failed root opens release their partial chains.
class MountRoots {
    struct Root {
        std::deque<inbox::Entry> chain;
        // Only these fixed firmware directories can become submounts.
        // Do not pin individual frameworks, app resources or failed lookups.
        inbox::Entry system, library, frameworks, privateFrameworks, cryptexes;
        inbox::Entry os, osSystem, osLibrary;
    };
    std::map<std::filesystem::path, Root> roots;
public:
    int acquire(const std::filesystem::path& base, bool firmware, std::string_view& path, HANDLE& parent) {
        auto [it, inserted] = roots.try_emplace(base);
        auto& root = it->second;
        parent = inserted ? inbox::directory(root.chain, base) : root.chain.back().handle;
        if (!parent) {
            roots.erase(it);
            return EACCES_;
        }
        if (!firmware || !path.starts_with("System/")) return 0;
        auto descend = [&](inbox::Entry& entry, std::wstring_view name) {
            if (!entry.handle) {
                BY_HANDLE_FILE_INFORMATION info{};
                if (int e = open(parent, name, FILE_TRAVERSE, FILE_OPEN, FILE_DIRECTORY_FILE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, entry.handle, info)) return e;
            }
            parent = entry.handle;
            path.remove_prefix(name.size() + 1);
            return 0;
        };
        if (int e = descend(root.system, L"System")) return e;
        if (path.starts_with("Cryptexes/")) {
            if (int e = descend(root.cryptexes, L"Cryptexes")) return e;
            // Framework logging probes repeatedly walk this alternate system
            // tree. Keep its handles distinct from the primary System/Library.
            if (!path.starts_with("OS/System/Library/")) return 0;
            if (int e = descend(root.os, L"OS")) return e;
            if (int e = descend(root.osSystem, L"System")) return e;
            return descend(root.osLibrary, L"Library");
        }
        if (!path.starts_with("Library/")) return 0;
        if (int e = descend(root.library, L"Library")) return e;
        if (path.starts_with("PrivateFrameworks/")) return descend(root.privateFrameworks, L"PrivateFrameworks");
        if (path.starts_with("Frameworks/")) return descend(root.frameworks, L"Frameworks");
        return 0;
    }
    void clear() { roots.clear(); }
};

struct Path {
    std::deque<inbox::Entry> chain;
    HANDLE parent = nullptr;
    std::wstring leaf;

    int resolve(const std::filesystem::path& home, std::string_view relative,
                MountRoots* pinned = nullptr, bool firmware = false) {
        if (home.empty() || home.relative_path().empty() || relative.empty()) return EACCES_;
        if (relative.size() >= idroid::path::kMax) return ENAMETOOLONG_;
        if (pinned) {
            if (int e = pinned->acquire(home, firmware, relative, parent)) return e;
        } else {
            parent = inbox::directory(chain, home);
            if (!parent) return EACCES_;
        }
        for (;;) {
            auto sep = relative.find('/');
            auto part = relative.substr(0, sep);
            if (part.empty()) return EACCES_;
            wchar_t wide[255];
            int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, part.data(), int(part.size()), wide, 255);
            if (!n) return GetLastError() == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG_ : EINVAL_;
            leaf.assign(wide, n);
            if (!inbox::component(leaf) || device(leaf)) return EACCES_;
            if (sep == relative.npos) return 0;
            // Keep every ancestor open without FILE_SHARE_DELETE, including
            // home. A concurrent rename cannot redirect the next lookup.
            auto& child = chain.emplace_back();
            BY_HANDLE_FILE_INFORMATION info{};
            if (int e = open(parent, leaf, FILE_TRAVERSE, FILE_OPEN, FILE_DIRECTORY_FILE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, child.handle, info)) return e;
            parent = child.handle;
            relative.remove_prefix(sep + 1);
        }
    }
};

struct Item : inbox::Entry {
    BY_HANDLE_FILE_INFORMATION info{};
    int lookup(const Path& path, bool probe = false) {
        return mutations::open(path.parent, path.leaf, probe ? 0 : DELETE, FILE_OPEN, 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | (probe ? FILE_SHARE_DELETE : 0), handle, info);
    }
    bool directory() const { return info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY; }
};

inline int remove(const std::filesystem::path& home, std::string_view path, bool directory) {
    Path p;
    if (int e = p.resolve(home, path)) return e;
    Item item;
    if (int e = item.lookup(p)) return e;
    if (item.directory() != directory) return directory ? ENOTDIR_ : EISDIR_;
    FILE_DISPOSITION_INFO_EX disposition{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS};
    return SetFileInformationByHandle(item.handle, FileDispositionInfoEx, &disposition, sizeof disposition)
        ? 0 : error();
}
} // namespace mutations

inline int dataMkdir(const std::filesystem::path& home, std::string_view path) {
    mutations::Path p;
    if (int e = p.resolve(home, path)) return e;
    mutations::Item dir;
    return mutations::open(p.parent, p.leaf, FILE_TRAVERSE, FILE_CREATE, FILE_DIRECTORY_FILE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, dir.handle, dir.info);
}

inline int dataUnlink(const std::filesystem::path& home, std::string_view path) {
    return mutations::remove(home, path, false);
}

inline int dataRmdir(const std::filesystem::path& home, std::string_view path) {
    return mutations::remove(home, path, true);
}

inline int dataRename(const std::filesystem::path& home, std::string_view from,
                      std::string_view to, bool exclusive = false) {
    using namespace idroid::darwin;
    mutations::Path oldPath, newPath;
    if (int e = oldPath.resolve(home, from)) return e;
    mutations::Item source, target;
    if (int e = source.lookup(oldPath)) return e;
    if (from == to) return 0;
    if (source.directory() && to.starts_with(from) && to.size() > from.size() && to[from.size()] == '/')
        return EINVAL_;
    if (int e = newPath.resolve(home, to)) return e;
    int probe = target.lookup(newPath, true);
    if (probe && probe != ENOENT_) return probe;
    if (!probe) {
        bool same = source.info.dwVolumeSerialNumber == target.info.dwVolumeSerialNumber &&
                    source.info.nFileIndexHigh == target.info.nFileIndexHigh &&
                    source.info.nFileIndexLow == target.info.nFileIndexLow;
        if (exclusive && !same) return EEXIST_;
        if (source.directory() != target.directory()) return source.directory() ? ENOTDIR_ : EISDIR_;
    }
    // The destination is a single leaf relative to a pinned handle. Replace
    // atomically, preserving open descriptors on the old destination.
    alignas(FILE_RENAME_INFO) unsigned char bytes[sizeof(FILE_RENAME_INFO) + 255 * sizeof(wchar_t)]{};
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(bytes);
    if (!exclusive && !probe)
        rename->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    rename->RootDirectory = newPath.parent;
    rename->FileNameLength = DWORD(newPath.leaf.size() * sizeof(wchar_t));
    std::memcpy(bytes + offsetof(FILE_RENAME_INFO, FileName), newPath.leaf.data(), rename->FileNameLength);
    // The Win32 wrapper rejects a non-null RootDirectory. Pass the
    // directory handle to the NT API and keep the entire lookup relative.
    IO_STATUS_BLOCK status{};
    auto rc = mutations::setFileInformation(source.handle, &status, rename,
        sizeof(FILE_RENAME_INFO) + rename->FileNameLength, mutations::renameInformationEx);
    return NT_SUCCESS(rc) ? 0 : mutations::error(RtlNtStatusToDosError(rc));
}
} // namespace iuwp
