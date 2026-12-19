// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winternl.h>
#include "kernel/darwin.h"
#include <cstddef>
#include <cstring>
#include <string_view>

namespace iuwp {
// XNU bsd/sys/mount.h __DARWIN_STRUCT_STATFS64, also used by iDroid
// kernel/bsd_fs.cpp fill_statfs. The guest ABI is independent of the host.
struct VolumeInfo {
    uint32_t f_bsize;
    int32_t f_iosize;
    uint64_t f_blocks, f_bfree, f_bavail, f_files, f_ffree;
    int32_t f_fsid[2];
    uint32_t f_owner, f_type, f_flags, f_fssubtype;
    char f_fstypename[16], f_mntonname[1024], f_mntfromname[1024];
    uint32_t f_flags_ext, f_reserved[7];
};
static_assert(sizeof(VolumeInfo) == 2168 && offsetof(VolumeInfo, f_fsid) == 48 &&
              offsetof(VolumeInfo, f_flags) == 64 && offsetof(VolumeInfo, f_fstypename) == 72 &&
              offsetof(VolumeInfo, f_mntonname) == 88 && offsetof(VolumeInfo, f_mntfromname) == 1112 &&
              offsetof(VolumeInfo, f_flags_ext) == 2136);

inline int volumeInfo(HANDLE file, std::string_view guestMount, bool readOnly, uint32_t guestUid,
                      VolumeInfo& out) {
    using namespace idroid::darwin;
    if (!file || file == INVALID_HANDLE_VALUE) return EBADF_;
    if (!guestMount.starts_with('/') || guestMount.find_first_of("\\:") != guestMount.npos ||
        guestMount.find('\0') != guestMount.npos) return EINVAL_;
    if (guestMount.size() >= sizeof out.f_mntonname) return ENAMETOOLONG_;
    if (GetFileType(file) != FILE_TYPE_DISK) return ENOTSUP_;

    // All queries use the same opened object, including after a rename.
    // FullSize distinguishes the caller's quota from the volume's free space.
    IO_STATUS_BLOCK status{};
    FILE_FS_FULL_SIZE_INFORMATION size{};
    FILE_FS_DEVICE_INFORMATION device{};
    if (!NT_SUCCESS(NtQueryVolumeInformationFile(file, &status, &size, sizeof size, FileFsFullSizeInformation)) ||
        !NT_SUCCESS(NtQueryVolumeInformationFile(file, &status, &device, sizeof device, FileFsDeviceInformation)))
        return EIO_;
    uint64_t unit = uint64_t(size.BytesPerSector) * size.SectorsPerAllocationUnit;
    if (!unit || unit > INT32_MAX || size.TotalAllocationUnits.QuadPart < 0 ||
        size.CallerAvailableAllocationUnits.QuadPart < 0 || size.ActualAvailableAllocationUnits.QuadPart < 0)
        return EOVERFLOW_;
    FILE_ID_INFO id{};
    DWORD attributes = 0;
    wchar_t type[MAX_PATH + 1]{};
    if (!GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof id) ||
        !GetVolumeInformationByHandleW(file, nullptr, 0, nullptr, nullptr, &attributes, type, MAX_PATH + 1))
        return EIO_;

    out = {};
    out.f_bsize = uint32_t(unit);
    out.f_iosize = int32_t(unit);
    out.f_blocks = uint64_t(size.TotalAllocationUnits.QuadPart);
    out.f_bfree = uint64_t(size.ActualAvailableAllocationUnits.QuadPart);
    out.f_bavail = uint64_t(size.CallerAvailableAllocationUnits.QuadPart);
    // Windows exposes no fixed inode pool. Keep the file counts unspecified.
    out.f_fsid[0] = int32_t(id.VolumeSerialNumber); // same as Files::stat().dev
    out.f_owner = guestUid;
    // XNU numbers VFS providers locally. All guest mounts use one Windows provider.
    out.f_type = out.f_fsid[1] = 1;
    constexpr uint32_t rdonly = 1, nosuid = 8, nodev = 0x10, removable = 0x200, local = 0x1000, root = 0x4000;
    constexpr DWORD removableMedia = 1, readOnlyDevice = 2, remoteDevice = 0x10; // ntddk.h
    out.f_flags = nosuid | nodev;
    if (readOnly || (attributes & FILE_READ_ONLY_VOLUME) || (device.Characteristics & readOnlyDevice))
        out.f_flags |= rdonly;
    if (device.Characteristics & removableMedia) out.f_flags |= removable;
    if (!(device.Characteristics & remoteDevice)) out.f_flags |= local;
    if (guestMount == "/") out.f_flags |= root;
    for (size_t i = 0; i + 1 < sizeof out.f_fstypename && type[i]; ++i) {
        auto c = type[i];
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        out.f_fstypename[i] = c <= 127 ? char(c) : '?';
    }
    // The source of a directory mount is its guest-visible alias. Never
    // copy a Windows path, device name, or volume label into guest memory.
    std::memcpy(out.f_mntonname, guestMount.data(), guestMount.size());
    std::memcpy(out.f_mntfromname, guestMount.data(), guestMount.size());
    return 0;
}
} // namespace iuwp
