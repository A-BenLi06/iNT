// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "files.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>
#include <vector>

namespace iuwp {
// EVFILT_VNODE, XNU bsd/sys/event.h. Observe the open file object even
// across rename or replacement. O_EVTONLY never grants data access.
struct VnodeWatch {
    static constexpr uint32_t removed = 1, written = 2, extended = 4, attributed = 8,
                              linked = 0x10, renamed = 0x20, revoked = 0x40;
    // XNU accepts NOTE_REVOKE in a combined subscription. Our mounts
    // cannot be forcibly unmounted. Unlink and close do not revoke a vnode.
    static constexpr uint32_t supported = removed | written | extended | attributed | linked | renamed | revoked;
    static constexpr auto interval = std::chrono::milliseconds(50);
    uint32_t pending = 0;
    bool gone = false, deleted = false, identified = false;
    FILE_ID_INFO identity{};
    int64_t lastWrite = 0, length = 0;
    DWORD attributes = 0, links = 0;
    std::wstring name;

    bool matches(const FILE_ID_INFO& other) const {
        return identified && identity.VolumeSerialNumber == other.VolumeSerialNumber &&
               !std::memcmp(&identity.FileId, &other.FileId, sizeof identity.FileId);
    }

    uint32_t sample(HANDLE handle, uint32_t mask, bool initial, uint32_t hint = 0) {
        using namespace idroid::darwin;
        if (gone || deleted) return 0;
        if (!handle) return EBADF_;
        FILE_STANDARD_INFO info{};
        if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof info)) return EIO_;
        if (info.DeletePending || !info.NumberOfLinks) {
            deleted = true;
            pending |= mask & (removed | linked);
            return 0;
        }
        if (!initial && info.NumberOfLinks != links) pending |= mask & linked;
        links = info.NumberOfLinks;
        if (!info.Directory) {
            if (initial)
                identified = GetFileInformationByHandleEx(handle, FileIdInfo, &identity, sizeof identity) != 0;
            if (!initial && info.EndOfFile.QuadPart > length) pending |= mask & extended;
            if (!initial && !hint && info.EndOfFile.QuadPart != length) pending |= mask & written;
            length = info.EndOfFile.QuadPart;
            pending |= mask & hint;
        }
        if (mask & (written | attributed)) {
            FILE_BASIC_INFO times{};
            if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &times, sizeof times)) return EIO_;
            if (!initial && !hint && lastWrite != times.LastWriteTime.QuadPart) pending |= mask & written;
            lastWrite = times.LastWriteTime.QuadPart;
            // Windows sets the archive bit on ordinary writes. It does not
            // correspond to a separate Darwin attribute change.
            constexpr DWORD visible = FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
            if (!initial && ((attributes ^ times.FileAttributes) & visible)) pending |= mask & attributed;
            attributes = times.FileAttributes;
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

// Both kinds of kqueue subscribe to changes in the same process. A queue
// owns its watches. Weak references let close, EV_DELETE and EV_ONESHOT
// drop them without keeping the file or the queue alive.
class VnodeMonitor {
    struct Registration {
        uint64_t fd, generation;
        uint32_t mask;
        std::weak_ptr<VnodeWatch> watch;
    };
    std::vector<Registration> registrations;
public:
    uint32_t attach(const Files& files, uint64_t fd, uint32_t mask, std::shared_ptr<VnodeWatch>& watch) {
        if (!mask || (mask & ~VnodeWatch::supported)) return idroid::darwin::ENOTSUP_;
        auto next = std::make_shared<VnodeWatch>();
        if (auto error = next->sample(files.vnodeHandle(fd), mask, true)) return error;
        if (next->identified) {
            std::erase_if(registrations, [](const auto& entry) { return entry.watch.expired(); });
            registrations.push_back({fd, files.generation(fd), mask, next});
        }
        watch = std::move(next);
        return 0;
    }

    // Windows may defer metadata updates until the writing handle closes.
    // XNU posts NOTE_WRITE on VNOP_WRITE and NOTE_ATTRIB on setattr, also
    // while EV_DISPATCH has temporarily disabled delivery.
    void fileChanged(const Files& files, uint64_t fd, uint32_t hint) {
        if (registrations.empty()) return;
        auto handle = files.vnodeHandle(fd);
        FILE_ID_INFO id{};
        if (!handle || !GetFileInformationByHandleEx(handle, FileIdInfo, &id, sizeof id)) return;
        std::erase_if(registrations, [&](const auto& entry) {
            auto watch = entry.watch.lock();
            if (!watch || watch->gone || watch->deleted || entry.generation != files.generation(entry.fd))
                return true;
            if (watch->matches(id)) watch->sample(files.vnodeHandle(entry.fd), entry.mask, false, hint);
            return false;
        });
    }
};
} // namespace iuwp
