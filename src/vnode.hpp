// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "files.hpp"

namespace iuwp {
// EVFILT_VNODE for directories. Borrow only the descriptor's metadata
// handle; no host path is reopened and O_EVTONLY grants no directory reads.
struct DirectoryWatch {
    static constexpr uint32_t removed = 1, written = 2, renamed = 0x20;
    static constexpr uint32_t supported = removed | written | renamed;
    static constexpr auto interval = std::chrono::milliseconds(50);
    uint32_t pending = 0;
    bool gone = false, deleted = false;
    int64_t lastWrite = 0;
    std::wstring name;

    uint32_t sample(HANDLE handle, uint32_t mask, bool initial) {
        using namespace idroid::darwin;
        if (gone || deleted) return 0;
        if (!handle) return EBADF_;
        FILE_STANDARD_INFO info{};
        if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof info)) return EIO_;
        if (!info.Directory) return ENOTSUP_;
        if (info.DeletePending || !info.NumberOfLinks) {
            deleted = true;
            pending |= mask & removed;
            return 0;
        }
        if (mask & written) {
            FILE_BASIC_INFO times{};
            if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &times, sizeof times)) return EIO_;
            if (!initial && lastWrite != times.LastWriteTime.QuadPart) pending |= written;
            lastWrite = times.LastWriteTime.QuadPart;
        }
        if (mask & renamed) {
            // FileNameInfo queries the current name of this object even
            // when the old directory entry has been replaced.
            alignas(FILE_NAME_INFO) unsigned char small[1024];
            auto* current = reinterpret_cast<FILE_NAME_INFO*>(small);
            std::vector<uint64_t> large;
            if (!GetFileInformationByHandleEx(handle, FileNameInfo, current, sizeof small)) {
                if (GetLastError() != ERROR_MORE_DATA) return EIO_;
                large.resize((sizeof(FILE_NAME_INFO) + 65536 + 7) / 8);
                current = reinterpret_cast<FILE_NAME_INFO*>(large.data());
                if (!GetFileInformationByHandleEx(handle, FileNameInfo, current, DWORD(large.size() * 8)))
                    return EIO_;
            }
            std::wstring_view value(current->FileName, current->FileNameLength / sizeof(wchar_t));
            if (!initial && name != value) pending |= renamed;
            name.assign(value);
        }
        return 0;
    }
};
} // namespace iuwp
