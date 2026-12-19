// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/vfs/mutations.hpp"
#include <cstdio>
#include <fstream>

namespace fs = std::filesystem;
using namespace iuwp;
using namespace idroid::darwin;
using namespace std::literals;
#define CHECK(condition) do { if (!(condition)) { std::printf("Mutation check failed at %d\n", __LINE__); return __LINE__; } } while (false)

struct Fixture {
    fs::path root, original = fs::current_path();
    ~Fixture() {
        std::error_code ec;
        fs::current_path(original, ec);
        fs::remove_all(root, ec);
    }
};

static std::string bytes(const fs::path& file) {
    std::ifstream input(file, std::ios::binary);
    return {std::istreambuf_iterator<char>{input}, {}};
}

int main() {
    auto root = fs::temp_directory_path() / (L"iUWP-Mutations-" + std::to_wstring(GetCurrentProcessId()) +
                                             L"-" + std::to_wstring(GetTickCount64()));
    CHECK(fs::create_directory(root));
    Fixture cleanup{root};
    fs::current_path(root);
    auto home = root / L"应用 数据";
    CHECK(fs::create_directory(home));
    CHECK(dataMkdir(home, "目录") == 0);
    CHECK(dataMkdir(home, "目录") == EEXIST_);
    CHECK(dataMkdir(home, "目录/sub") == 0);
    CHECK(dataMkdir(home, "missing/sub") == ENOENT_);
    CHECK(dataMkdir(home, "other") == 0);
    CHECK(dataRename(home, "other", "目录") == ENOTEMPTY_);
    CHECK(dataRename(home, "目录", "other") == 0);
    CHECK(dataRename(home, "other", "目录") == 0);
    CHECK(fs::is_directory(home / L"目录" / "sub"));
    CHECK(dataUnlink(home, "目录") == EISDIR_);
    CHECK(dataRmdir(home, "目录") == ENOTEMPTY_);
    CHECK(dataRmdir(home, "目录/sub") == 0);
    CHECK(dataRmdir(home, "目录/sub") == ENOENT_);
    CHECK(dataRename(home, "目录", "目录/sub") == EINVAL_);
    CHECK(dataRename(home, "目录", "folder") == 0);
    CHECK(fs::is_directory(home / "folder"));
    {
        // The pinned parent cannot be moved outside home between
        // resolving it and creating or replacing a child.
        mutations::Path pinned;
        CHECK(pinned.resolve(home, "folder/child") == 0);
        CHECK(!MoveFileW((home / "folder").c_str(), (root / "away").c_str()));
        CHECK(!fs::exists(root / "away"));
    }
    CHECK(dataRename(home, "folder", "moved") == 0);
    CHECK(dataRename(home, "moved", "folder") == 0);
    {
        mutations::Path path;
        CHECK(path.resolve(home, "folder") == 0);
        mutations::Item handle;
        CHECK(mutations::open(path.parent, path.leaf, GENERIC_WRITE, FILE_OPEN, FILE_NON_DIRECTORY_FILE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, handle.handle, handle.info) == EISDIR_);
        CHECK(!handle.handle);
    }

    auto file = home / "file", dest = home / "folder" / L"文档.txt";
    CHECK(std::ofstream(file) << "new");
    CHECK(std::ofstream(dest) << "old");
    CHECK(dataRmdir(home, "file") == ENOTDIR_);
    CHECK(dataMkdir(home, "file/sub") == ENOTDIR_);
    CHECK(dataRename(home, "file", "file") == 0);
    CHECK(dataRename(home, "file", "folder") == EISDIR_);
    CHECK(dataRename(home, "folder", "file") == ENOTDIR_);
    CHECK(dataRename(home, "file", "folder/文档.txt", true) == EEXIST_);
    CHECK(bytes(file) == "new" && bytes(dest) == "old");
    {
        inbox::Entry reader;
        reader.handle = CreateFileW(dest.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE |
                                    FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(reader.handle != INVALID_HANDLE_VALUE);
        CHECK(dataRename(home, "file", "folder/文档.txt") == 0);
        CHECK(!fs::exists(file) && bytes(dest) == "new");
        char previous[4]{};
        DWORD n = 0;
        CHECK(ReadFile(reader.handle, previous, 3, &n, nullptr) && n == 3 && previous == "old"sv);
    }
    CHECK(dataRename(home, "folder/文档.txt", "Case", true) == 0);
    CHECK(dataRename(home, "Case", "case", true) == 0);
    CHECK(dataUnlink(home, "case") == 0);
    CHECK(dataUnlink(home, "case") == ENOENT_);
    CHECK(dataRmdir(home, "folder") == 0);

    for (auto path : {""sv, "."sv, ".."sv, "//a"sv, "/a"sv, "a/"sv, "a//b"sv, "../x"sv, "a\\b"sv,
                      "C:x"sv, "x:$DATA"sv, "a."sv, "name "sv, "com¹.log"sv, "lPt3"sv, "NUL.dat"sv,
                      "Con .txt"sv, "CONOUT$"sv, "a\0b"sv, "\xf0\x80\x80\x80"sv}) {
        CHECK(dataMkdir(home, path) != 0);
    }
    CHECK(dataMkdir(home, std::string(256, 'a')) == ENAMETOOLONG_);
    CHECK(fs::is_empty(home));

    auto outside = root / "outside";
    CHECK(fs::create_directory(outside));
    CHECK(std::ofstream(outside / "original") << "untouched");
    CHECK(std::ofstream(file) << "kept");
    fs::create_hard_link(outside / "original", home / "alias");
    CHECK(dataUnlink(home, "alias") == EACCES_);
    CHECK(dataRename(home, "alias", "moved") == EACCES_);
    CHECK(dataRename(home, "file", "alias") == EACCES_);
    CHECK(fs::equivalent(home / "alias", outside / "original"));
    {
        mutations::Path path;
        CHECK(path.resolve(home, "alias") == 0);
        mutations::Item handle;
        CHECK(mutations::open(path.parent, path.leaf, GENERIC_WRITE, FILE_OPEN_IF, FILE_NON_DIRECTORY_FILE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, handle.handle, handle.info) == EACCES_);
        CHECK(!handle.handle);
        CHECK(mutations::open(path.parent, path.leaf, GENERIC_WRITE, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, handle.handle, handle.info) == EINVAL_);
        CHECK(!handle.handle);
    }
    CHECK(dataRename(home, "../outside/original", "stolen") == EACCES_);
    CHECK(dataRename(home, "file", "../outside/original") == EACCES_);
    CHECK(dataUnlink(home, "../outside/original") == EACCES_);

    std::error_code ec;
    fs::create_directory_symlink(outside, home / "jump", ec);
    if (!ec) {
        fs::create_symlink(outside / "original", home / "link");
        CHECK(dataMkdir(home, "jump/sub") == ELOOP_);
        CHECK(dataUnlink(home, "jump/original") == ELOOP_);
        CHECK(dataRename(home, "jump/original", "stolen") == ELOOP_);
        CHECK(dataRename(home, "file", "jump/original") == ELOOP_);
        CHECK(dataRename(home, "file", "link") == ELOOP_);
        CHECK(dataUnlink(home, "link") == ELOOP_ && dataRmdir(home, "jump") == ELOOP_);
        CHECK(dataMkdir(home / "jump", "sub") != 0);
        CHECK(fs::is_symlink(home / "jump") && fs::is_symlink(home / "link"));
        CHECK(fs::remove(home / "link") && fs::remove(home / "jump"));
    } else {
        std::puts("SKIP symlink creation unavailable");
    }
    CHECK(bytes(file) == "kept" && bytes(outside / "original") == "untouched");
    CHECK(!fs::exists(outside / "sub"));
    std::puts("Directory mutations passed");
    return 0;
}
