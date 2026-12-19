// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../guest/present.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace iuwp {
namespace inbox {
// ioswine document_picker_delivery.h and android/surface/src/common/protocol.h.
inline constexpr int64_t maxBytes = 1LL << 30;
inline constexpr size_t maxLeaf = 255;

inline bool component(std::wstring_view name) {
    return !name.empty() && name.size() <= 255 && name.back() != L'.' && name.back() != L' ' &&
        name.find_first_of(L"\\/:*?\"<>|") == name.npos &&
        std::none_of(name.begin(), name.end(), [](wchar_t c) {
            return c < 32 || (c >= 0x7f && c <= 0x9f);
        });
}

// Open one path component relative to a pinned directory. No path lookup
// through a previously checked string, including during failure cleanup.
struct Entry {
    HANDLE handle = nullptr;
    bool rollback = false;
    Entry() = default;
    Entry(const Entry&) = delete;
    Entry& operator=(const Entry&) = delete;
    ~Entry() {
        if (!handle || handle == INVALID_HANDLE_VALUE) return;
        if (rollback) {
            // Unlink on closing our handle, even if a scanner still has
            // the child open when we attempt to remove its parent.
            // Earlier files in a failed batch may already be read-only.
            FILE_DISPOSITION_INFO_EX unlink{FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS |
                                             FILE_DISPOSITION_FLAG_IGNORE_READONLY_ATTRIBUTE};
            if (!SetFileInformationByHandle(handle, FileDispositionInfoEx, &unlink, sizeof unlink)) {
                FILE_BASIC_INFO basic{};
                if (GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof basic) &&
                    (basic.FileAttributes & FILE_ATTRIBUTE_READONLY)) {
                    basic.FileAttributes &= ~FILE_ATTRIBUTE_READONLY;
                    if (!basic.FileAttributes) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
                    SetFileInformationByHandle(handle, FileBasicInfo, &basic, sizeof basic);
                }
                FILE_DISPOSITION_INFO remove{TRUE};
                SetFileInformationByHandle(handle, FileDispositionInfo, &remove, sizeof remove);
            }
        }
        CloseHandle(handle);
    }

    bool open(HANDLE parent, std::wstring_view name, bool directory, ULONG disposition) {
        if (!parent || !component(name)) return false;
        USHORT bytes = USHORT(name.size() * sizeof(wchar_t));
        UNICODE_STRING part{bytes, bytes, const_cast<PWSTR>(name.data())};
        OBJECT_ATTRIBUTES attrs{};
        InitializeObjectAttributes(&attrs, &part, OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE, parent, nullptr);
        IO_STATUS_BLOCK status{};
        ULONG options = FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT |
                        (directory ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
        DWORD access = directory ? FILE_TRAVERSE | FILE_READ_ATTRIBUTES | SYNCHRONIZE :
                       disposition == FILE_OPEN ? FILE_GENERIC_READ : FILE_GENERIC_WRITE | FILE_READ_ATTRIBUTES;
        if (disposition != FILE_OPEN) access |= DELETE;
        DWORD share = directory ? FILE_SHARE_READ | FILE_SHARE_WRITE :
                      disposition == FILE_OPEN ? FILE_SHARE_READ : 0;
        HANDLE result = nullptr;
        auto rc = NtCreateFile(&result, access, &attrs, &status, nullptr,
                FILE_ATTRIBUTE_NORMAL, share, disposition, options, nullptr, 0);
        if (!NT_SUCCESS(rc)) return false;
        handle = result;
        rollback = status.Information == FILE_CREATED;
        FILE_BASIC_INFO basic{};
        return GetFileType(handle) == FILE_TYPE_DISK &&
            GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof basic) &&
            !(basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            bool(basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
    }

    bool ensureDirectory(HANDLE parent, std::wstring_view name) {
        // Existing directories need no delete access. They may also be
        // pinned as ancestors of the selected document.
        return open(parent, name, true, FILE_OPEN) ||
            (!handle && open(parent, name, true, FILE_CREATE));
    }
};

inline HANDLE directory(std::deque<Entry>& chain, const std::filesystem::path& path) {
    auto drive = path.root_name().native();
    if (!path.is_absolute() || drive.size() != 2 || drive[1] != L':' ||
        !((drive[0] >= L'A' && drive[0] <= L'Z') || (drive[0] >= L'a' && drive[0] <= L'z'))) return nullptr;
    auto root = path.root_path();
    auto type = GetDriveTypeW(root.c_str());
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_CDROM && type != DRIVE_RAMDISK)
        return nullptr;
    HANDLE parent = chain.emplace_back().handle = CreateFileW(root.c_str(), FILE_TRAVERSE |
        FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (parent == INVALID_HANDLE_VALUE) return nullptr;
    for (const auto& part : path.relative_path()) {
        auto& child = chain.emplace_back();
        if (!child.open(parent, part.native(), true, FILE_OPEN)) return nullptr;
        parent = child.handle;
    }
    return parent;
}

// ioswine photos_bridge.c validates the prefix of the staged photo. Check
// the same handle used for copying before creating anything in the guest.
inline bool photoHeader(HANDLE source, int64_t size) {
    constexpr std::array<unsigned char, 8> png{137, 80, 78, 71, 13, 10, 26, 10};
    if (size < 8 || size > IUWP_PHOTO_MAX_BYTES) return false;
    std::array<unsigned char, 8> bytes{};
    DWORD read;
    if (!ReadFile(source, bytes.data(), DWORD(bytes.size()), &read, nullptr) || read != bytes.size())
        return false;
    bool jpeg = bytes[0] == 0xff && bytes[1] == 0xd8 && bytes[2] == 0xff;
    return (jpeg || bytes == png) && SetFilePointerEx(source, {}, nullptr, FILE_BEGIN);
}

inline bool copy(HANDLE source, HANDLE output, int64_t size, bool readOnly,
                 const std::function<bool()>& cancelled) {
    std::array<unsigned char, 65536> buffer;
    while (size > 0) {
        if (cancelled && cancelled()) return false;
        DWORD read = 0, written = 0;
        auto chunk = DWORD(std::min<int64_t>(size, buffer.size()));
        if (!ReadFile(source, buffer.data(), chunk, &read, nullptr) || !read ||
            !WriteFile(output, buffer.data(), read, &written, nullptr) || read != written) return false;
        size -= read;
    }
    FILE_STANDARD_INFO info{};
    if ((cancelled && cancelled()) || !FlushFileBuffers(output) ||
        !GetFileInformationByHandleEx(output, FileStandardInfo, &info, sizeof info) || info.NumberOfLinks != 1)
        return false;
    if (cancelled && cancelled()) return false;
    if (!readOnly) return true;
    FILE_BASIC_INFO basic{};
    basic.FileAttributes = FILE_ATTRIBUTE_READONLY;
    return SetFileInformationByHandle(output, FileBasicInfo, &basic, sizeof basic);
}
} // namespace inbox

enum class DocumentInbox { Temporary, Documents };

inline std::vector<std::string> importDocuments(const std::filesystem::path& home,
        const std::vector<std::filesystem::path>& files, const std::function<bool()>& cancelled = {},
        bool photo = false, DocumentInbox destination = DocumentInbox::Temporary) {
    if (files.empty() || files.size() > IUWP_DOCUMENT_COUNT || (photo && files.size() != 1) ||
        home.relative_path().empty()) return {};
    struct Document {
        inbox::Entry source, folder, output;
        std::wstring leaf, request;
        int64_t size;
    };
    // Pin and check every source, including the combined size, before
    // creating anything in the app's directory. Copy from those same handles.
    std::deque<inbox::Entry> chain;
    inbox::Entry folder, box;
    std::deque<Document> documents;
    std::vector<std::string> guest;
    int64_t remaining = inbox::maxBytes;
    bool temporary = destination == DocumentInbox::Temporary;
    std::string prefix = temporary ? "/Data/tmp/Inbox/" : "/Data/Documents/Inbox/";
    for (const auto& file : files) {
        auto& doc = documents.emplace_back();
        doc.leaf = file.filename().native();
        if (!inbox::component(doc.leaf)) return {};
        char utf8[inbox::maxLeaf];
        int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, doc.leaf.data(), int(doc.leaf.size()),
                                         utf8, sizeof utf8, nullptr, nullptr);
        if (!length || !doc.source.open(inbox::directory(chain, file.parent_path()), doc.leaf, false, FILE_OPEN))
            return {};
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(doc.source.handle, &size) || size.QuadPart < 0 || size.QuadPart > remaining) return {};
        doc.size = size.QuadPart;
        remaining -= doc.size;
        if (photo && !inbox::photoHeader(doc.source.handle, doc.size)) return {};

        uint64_t id = 0;
        if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&id), sizeof id,
                            BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0 || !id) return {};
        std::string request(17, 'r');
        for (size_t i = 16; i; --i, id >>= 4) request[i] = "0123456789abcdef"[id & 15];
        doc.request.assign(request.begin(), request.end());
        guest.emplace_back(prefix + request + "/" + std::string(utf8, length));
    }
    // Each leaf gets its own folder so duplicate names stay unchanged. Keep
    // all outputs exclusively open until the entire selection succeeds.
    if (!folder.ensureDirectory(inbox::directory(chain, home), temporary ? L"tmp" : L"Documents") ||
        !box.ensureDirectory(folder.handle, L"Inbox")) return {};
    for (auto& doc : documents) {
        if (!doc.folder.open(box.handle, doc.request, true, FILE_CREATE) ||
            !doc.output.open(doc.folder.handle, doc.leaf, false, FILE_CREATE) ||
            !inbox::copy(doc.source.handle, doc.output.handle, doc.size, temporary, cancelled)) return {};
    }
    if (cancelled && cancelled()) return {};
    for (auto& doc : documents) doc.output.rollback = doc.folder.rollback = false;
    box.rollback = folder.rollback = false;
    return guest;
}

inline std::optional<std::string> importDocument(const std::filesystem::path& home,
        const std::filesystem::path& file, const std::function<bool()>& cancelled = {}, bool photo = false) {
    auto guest = importDocuments(home, {file}, cancelled, photo);
    if (guest.empty()) return {};
    return std::move(guest.front());
}
} // namespace iuwp
