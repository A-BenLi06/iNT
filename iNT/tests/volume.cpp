// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/vfs/volume.hpp"
#include <cstdio>
#include <filesystem>
#include <string>

using namespace idroid::darwin;
using namespace iuwp;
#define CHECK(c) do { if (!(c)) { std::printf("Volume check failed at %d, Win32 %lu\n", __LINE__, GetLastError()); return __LINE__; } } while (false)

int main() {
    constexpr DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    auto path = std::filesystem::temp_directory_path();
    auto directory = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, share, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    CHECK(directory != INVALID_HANDLE_VALUE);
    VolumeInfo data{};
    std::memset(&data, 0xcc, sizeof data);
    CHECK(volumeInfo(directory, "/Data", false, 501, data) == 0);
    CHECK(data.f_owner == 501 && (data.f_flags & 0x4001) == 0);
    CHECK(std::string_view(data.f_mntonname) == "/Data" && std::string_view(data.f_mntfromname) == "/Data");
    CHECK(data.f_fstypename[0] && !data.f_fstypename[15]);
    CHECK(!data.f_flags_ext && !data.f_reserved[6] && !data.f_mntfromname[1023]);
    CHECK(data.f_type && data.f_type == uint32_t(data.f_fsid[1]));
    FILE_ID_INFO id{};
    CHECK(GetFileInformationByHandleEx(directory, FileIdInfo, &id, sizeof id));
    CHECK(int32_t(id.VolumeSerialNumber) == data.f_fsid[0]);
    DWORD sectors, bytes, free, total;
    wchar_t root[MAX_PATH]{};
    CHECK(GetVolumePathNameW(path.c_str(), root, MAX_PATH));
    CHECK(GetDiskFreeSpaceW(root, &sectors, &bytes, &free, &total));
    CHECK(data.f_bsize == uint64_t(sectors) * bytes && data.f_iosize > 0);
    ULARGE_INTEGER available{}, capacity{}, unused{};
    CHECK(GetDiskFreeSpaceExW(path.c_str(), &available, &capacity, &unused));
    CHECK(data.f_blocks * data.f_bsize == capacity.QuadPart);
    // Space can move between queries, especially during concurrent builds.
    auto closeEnough = [&](uint64_t blocks, uint64_t reported) {
        auto measured = blocks * data.f_bsize;
        return (measured > reported ? measured - reported : reported - measured) < (1ull << 26);
    };
    CHECK(closeEnough(data.f_bavail, available.QuadPart) && closeEnough(data.f_bfree, unused.QuadPart));
    CHECK(CloseHandle(directory));

    auto name = path / (L"iUWP-volume-" + std::to_wstring(GetCurrentProcessId()));
    auto file = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, share, nullptr,
                            CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    VolumeInfo app{};
    CHECK(volumeInfo(file, "/App", true, 0, app) == 0);
    CHECK(app.f_blocks == data.f_blocks && app.f_bsize == data.f_bsize && app.f_owner == 0);
    CHECK((app.f_flags & 0x4001) == 1 && app.f_fsid[0] == data.f_fsid[0]);
    CHECK(std::string_view(app.f_mntonname) == "/App" && std::string_view(app.f_mntfromname) == "/App");
    CHECK(volumeInfo(file, "/", true, 0, app) == 0 && (app.f_flags & 0x4001) == 0x4001);
    CHECK(volumeInfo(file, std::string(1024, '/'), false, 0, app) == ENAMETOOLONG_);
    CHECK(volumeInfo(file, "C:\\private", false, 0, app) == EINVAL_);
    CHECK(CloseHandle(file));
    CHECK(volumeInfo(nullptr, "/Data", false, 0, app) == EBADF_);
    CHECK(volumeInfo(INVALID_HANDLE_VALUE, "/Data", false, 0, app) == EBADF_);
    std::puts("Volume tests passed");
}
