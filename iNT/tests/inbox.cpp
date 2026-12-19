// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/vfs/files.hpp"
#include "../src/windows/document.hpp"
#include <winioctl.h>
#include <cstdio>
#include <fstream>

namespace fs = std::filesystem;
using namespace iuwp;
#define CHECK(condition) do { if (!(condition)) { std::printf("Inbox check failed at %d\n", __LINE__); return __LINE__; } } while (false)

struct Fixture {
    fs::path root;
    ~Fixture() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

static std::string bytes(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>{in}, {});
}

int main() {
    auto root = fs::temp_directory_path() / (L"iUWP-Inbox-" + std::to_wstring(GetCurrentProcessId()) +
                                             L"-" + std::to_wstring(GetTickCount64()));
    CHECK(fs::create_directory(root));
    Fixture cleanup{root};
    auto home = root / L"应用 数据", box = home / "tmp" / "Inbox";
    auto source = root / L"文档 \U0001f642.txt";
    CHECK(acceptsDocument(source, "md;TXT") && acceptsDocument(source, ""));
    CHECK(acceptsDocument(L"archive.tar.gz", "tar.gz"));
    CHECK(!acceptsDocument(source, "md") && !acceptsDocument(L"txt", "txt"));
    for (auto bad : {"*.*", "../foo", ";txt", "txt;", "a;;b", "txt|*.exe", "txt;*.txt"})
        CHECK(!acceptsDocument(source, bad));
    CHECK(fs::create_directory(home));
    std::string payload(150000, '\0');
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = char(i);
    CHECK(std::ofstream(source, std::ios::binary) << payload);
    auto attrs = GetFileAttributesW(source.c_str());
    Mounts paths;
    paths.home = home;
    Files guest;
    guest.mount(paths);
    // A read-only root is pinned across opens, but neither guest path
    // components nor their metadata may be cached across replacement.
    auto bundle = root / "Bundle", moved = root / "Moved";
    auto resources = bundle / "Resources", title = resources / "title";
    {
        Files app;
        Mounts appPaths;
        appPaths.bundle = bundle;
        app.mount(appPaths);
        auto openTitle = [&] { return app.open("/App/Resources/title", idroid::darwin::O_RDONLY_); };
        CHECK(openTitle().error); // A failed root lookup must be retried.
        CHECK(fs::create_directories(resources));
        CHECK(std::ofstream(title) << "first");
        auto first = openTitle();
        CHECK(!first.error && !app.close(first.value).error);
        CHECK(!MoveFileW(bundle.c_str(), moved.c_str()));
        CHECK(MoveFileW(resources.c_str(), (bundle / "Old").c_str()));
        CHECK(fs::create_directory(resources));
        fs::create_hard_link(source, title);
        auto denied = openTitle();
        CHECK(denied.error && denied.value == idroid::darwin::EACCES_);
        CHECK(fs::remove(title));
        CHECK(std::ofstream(title) << "next");
        auto next = openTitle();
        char text[4]{};
        CHECK(!next.error && !app.readAt(next.value, 0, text, sizeof text).error);
        CHECK(std::string_view(text, sizeof text) == "next" && !app.close(next.value).error);
    }
    CHECK(MoveFileW(bundle.c_str(), moved.c_str()));

    // Only fixed firmware ancestors are pinned. Retry missing components,
    // and revalidate both the framework and its file on every lookup.
    auto system = root / "System", frameworks = system / "Library" / "PrivateFrameworks";
    auto framework = frameworks / "Demo.framework", info = framework / "Info.plist";
    {
        Files firmware;
        Mounts paths;
        paths.sysroot = root;
        firmware.mount(paths);
        auto lookup = [&] {
            return firmware.open("/System/Library/PrivateFrameworks/Demo.framework/Info.plist",
                                 idroid::darwin::O_RDONLY_);
        };
        CHECK(lookup().error);
        CHECK(fs::create_directories(framework));
        CHECK(lookup().error);
        CHECK(std::ofstream(info) << "info");
        auto result = lookup();
        CHECK(!result.error && !firmware.close(result.value).error);
        CHECK(!MoveFileW(frameworks.c_str(), (root / "MovedFrameworks").c_str()));
        CHECK(MoveFileW(framework.c_str(), (frameworks / "Old").c_str()));
        CHECK(fs::create_directory(framework));
        fs::create_hard_link(source, info);
        auto denied = lookup();
        CHECK(denied.error && denied.value == idroid::darwin::EACCES_);
        CHECK(fs::remove(info));
        auto alternate = system / "Cryptexes" / "OS" / "System" / "Library";
        auto probe = [&] {
            return firmware.open("/System/Cryptexes/OS/System/Library/Preferences/log.plist",
                                 idroid::darwin::O_RDONLY_);
        };
        CHECK(fs::create_directories(system / "Library" / "Preferences"));
        CHECK(std::ofstream(system / "Library" / "Preferences" / "log.plist") << "primary");
        CHECK(probe().error);
        CHECK(fs::create_directories(alternate));
        CHECK(probe().error);
        CHECK(!MoveFileW(alternate.c_str(), (root / "MovedLibrary").c_str()));
        auto prefs = alternate / "Preferences";
        CHECK(fs::create_directory(prefs));
        CHECK(std::ofstream(prefs / "log.plist") << "alternate");
        auto log = probe();
        CHECK(!log.error && !firmware.close(log.value).error);
        CHECK(MoveFileW(prefs.c_str(), (alternate / "Old").c_str()));
        CHECK(probe().error);
        paths.sysroot = moved;
        firmware.mount(paths);
        CHECK(lookup().error);
        CHECK(MoveFileW(alternate.c_str(), (root / "MovedLibrary").c_str()));
        CHECK(MoveFileW(frameworks.c_str(), (root / "MovedFrameworks").c_str()));
    }

    constexpr std::string_view prefix = "/Data/tmp/Inbox/r";
    std::string previous;
    for (unsigned pass = 0; pass < 2; ++pass) {
        auto path = importDocument(home, source);
        CHECK(path && path->starts_with(prefix) && *path != previous);
        auto id = path->substr(prefix.size(), 16);
        CHECK(id.size() == 16 && id.find_first_not_of("0123456789abcdef") == id.npos);
        CHECK(path->substr(prefix.size() + 16) == "/文档 \U0001f642.txt");
        auto copy = box / ("r" + id) / source.filename();
        CHECK(fs::is_regular_file(copy) && fs::hard_link_count(copy) == 1 && !fs::equivalent(source, copy));
        CHECK(GetFileAttributesW(copy.c_str()) & FILE_ATTRIBUTE_READONLY);
        CHECK(std::distance(fs::directory_iterator(copy.parent_path()), fs::directory_iterator{}) == 1);
        auto opened = guest.open(*path, idroid::darwin::O_RDONLY_);
        CHECK(!opened.error);
        std::string result(payload.size(), '\0');
        auto read = guest.readAt(opened.value, 0, result.data(), DWORD(result.size()));
        CHECK(!read.error && read.value == payload.size() && result == payload);
        CHECK(!guest.close(opened.value).error);
        CHECK(guest.open(*path, idroid::darwin::O_WRONLY_).error);
        CHECK(bytes(source) == payload && GetFileAttributesW(source.c_str()) == attrs);
        CHECK(SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_NORMAL));
        previous = *path;
        if (!pass) {
            payload.clear();
            CHECK(std::ofstream(source, std::ios::binary));
        }
    }

    auto other = root / "other";
    CHECK(fs::create_directory(other));
    CHECK(!importDocument(other, root) && !importDocument(other, root / "missing"));
    CHECK(!importDocument(other, root / "other" / ".." / source.filename()));
    CHECK(!importDocument(other, fs::path(source.native() + L"::$DATA")));
    auto longName = root / (std::wstring(86, L'文') + L".txt");
    CHECK(std::ofstream(longName, std::ios::binary));
    CHECK(!importDocument(other, longName));
    CHECK(!importDocument(other / ".." / "other", source));
    CHECK(!importDocument({}, source) && !importDocument(other, {}));
    CHECK(fs::is_empty(other));

    // Fail during the second chunk. Drop only the newly created request.
    CHECK(std::ofstream(source, std::ios::binary) << std::string(131072, 'z'));
    // Cancel before the second block and again just before read-only
    // publication. Neither a partial file nor an empty directory survives.
    for (int stop : {2, 4}) {
        int checks = 0;
        CHECK(!stageDocument(other, source, {"txt"}, [&] { return ++checks == stop; }));
        CHECK(checks == stop && fs::is_empty(other));
    }
    CHECK(bytes(source) == std::string(131072, 'z'));
    constexpr PickFilter multiple{"txt", false, true};
    CHECK(fs::create_directory(root / "second"));
    auto second = root / "second" / source.filename();
    auto wrongType = root / "second" / "notes.md";
    CHECK(std::ofstream(second, std::ios::binary) << "second");
    CHECK(std::ofstream(wrongType, std::ios::binary) << "notes");
    CHECK(stageDocuments(other, {}, multiple).empty());
    CHECK(stageDocuments(other, {source, second}, {"txt"}).empty());
    CHECK(stageDocuments(other, {source, wrongType}, multiple).empty());
    CHECK(stageDocuments(other, {source, root / "missing.txt"}, multiple).empty());
    CHECK(importDocuments(other, std::vector<fs::path>(IUWP_DOCUMENT_COUNT + 1, second)).empty());
    CHECK(fs::is_empty(other));
    // Cancel when starting the second file, then after both are read-only.
    for (int stop : {5, 8}) {
        int checks = 0;
        CHECK(stageDocuments(other, {source, second}, multiple, [&] { return ++checks == stop; }).empty());
        CHECK(checks == stop && fs::is_empty(other));
    }
    CHECK(bytes(second) == "second" && bytes(source) == std::string(131072, 'z'));
    {
        inbox::Entry locked;
        locked.handle = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                    nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(locked.handle != INVALID_HANDLE_VALUE && LockFile(locked.handle, 65536, 0, 1, 0));
        CHECK(!importDocument(other, source));
        CHECK(fs::is_empty(other));
        // A read error after one completed copy rolls back only this batch.
        CHECK(stageDocuments(home, {second, source}, multiple).empty());
        CHECK(std::distance(fs::directory_iterator(box), fs::directory_iterator{}) == 2);
    }
    {
        inbox::Entry large;
        large.handle = CreateFileW((root / "large").c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                   nullptr, CREATE_NEW, 0, nullptr);
        DWORD count;
        CHECK(large.handle != INVALID_HANDLE_VALUE);
        CHECK(DeviceIoControl(large.handle, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &count, nullptr));
        LARGE_INTEGER end{};
        end.QuadPart = inbox::maxBytes + 1;
        CHECK(SetFilePointerEx(large.handle, end, nullptr, FILE_BEGIN) && SetEndOfFile(large.handle));
    }
    CHECK(!importDocument(other, root / "large") && fs::is_empty(other));
    // Test the cumulative byte limit before any copies, then cancel at the
    // first block when the selection is exactly at the limit.
    for (int extra : {1, 0}) {
        fs::resize_file(root / "large", inbox::maxBytes - fs::file_size(source) + extra);
        int checks = 0;
        CHECK(importDocuments(other, {source, root / "large"}, [&] { ++checks; return true; }).empty());
        CHECK(checks == 1 - extra && fs::is_empty(other));
    }

    auto link = root / "link";
    std::error_code ec;
    fs::create_symlink(source, link, ec);
    if (ec) {
        std::puts("SKIP Inbox symlink tests: symlink creation unavailable");
    } else {
        CHECK(!importDocument(other, link));
        CHECK(importDocuments(other, {source, link}).empty() && fs::is_empty(other));
        CHECK(fs::remove(link));
        fs::create_directory_symlink(root, link);
        CHECK(!importDocument(other, link / source.filename()));
        CHECK(!importDocument(link / "other", source));
        CHECK(fs::remove(link));
        CHECK(fs::create_directory(other / "tmp"));
        fs::create_directory_symlink(box, other / "tmp" / "Inbox");
        CHECK(!importDocument(other, source));
        CHECK(fs::remove(other / "tmp" / "Inbox"));
        CHECK(fs::remove(other / "tmp"));
        CHECK(std::distance(fs::directory_iterator(box), fs::directory_iterator{}) == 2);
    }
    // The maximum selection preserves order, duplicate leaf names, UTF-8
    // and each file's independent read-only copy.
    std::vector<fs::path> selection{source, second};
    while (selection.size() < IUWP_DOCUMENT_COUNT) {
        auto path = root / (std::to_string(selection.size()) + ".txt");
        CHECK(std::ofstream(path, std::ios::binary) << selection.size());
        selection.push_back(path);
    }
    auto pathsInGuest = stageDocuments(home, selection, multiple);
    CHECK(pathsInGuest.size() == selection.size());
    CHECK(std::distance(fs::directory_iterator(box), fs::directory_iterator{}) == 2 + IUWP_DOCUMENT_COUNT);
    for (size_t i = 0; i < selection.size(); ++i) {
        const auto& path = pathsInGuest[i];
        CHECK(path.starts_with(prefix));
        auto copy = box / ("r" + path.substr(prefix.size(), 16)) / selection[i].filename();
        CHECK(bytes(copy) == bytes(selection[i]) && !fs::equivalent(copy, selection[i]));
        CHECK(GetFileAttributesW(copy.c_str()) & FILE_ATTRIBUTE_READONLY);
        CHECK(guest.open(path, idroid::darwin::O_WRONLY_).error);
        CHECK(SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_NORMAL));
    }
    // A user can select an existing file under the app's tmp folder.
    auto local = home / "tmp" / "local.txt";
    CHECK(std::ofstream(local, std::ios::binary) << "local");
    auto nested = importDocument(home, local);
    CHECK(nested && nested->starts_with(prefix));
    auto result = home / nested->substr(Mounts::data.size());
    CHECK(bytes(result) == "local" && !fs::equivalent(local, result));
    CHECK(SetFileAttributesW(result.c_str(), FILE_ATTRIBUTE_NORMAL));

    // A photo is checked before any directories are created. The same
    // extension filter on an ordinary document must not imply a photo.
    constexpr PickFilter photos{IUWP_PHOTO_TYPES, true};
    auto png = root / L"图片.PNG";
    CHECK(std::ofstream(png, std::ios::binary) << "document");
    CHECK(!stageDocument(other, png, photos) && fs::is_empty(other));
    auto document = stageDocument(home, png, {IUWP_PHOTO_TYPES});
    CHECK(document && document->starts_with(prefix));
    auto ordinary = box / ("r" + document->substr(prefix.size(), 16)) / png.filename();
    CHECK(bytes(ordinary) == "document" && SetFileAttributesW(ordinary.c_str(), FILE_ATTRIBUTE_NORMAL));
    CHECK(std::ofstream(png, std::ios::binary) << "\x89PNG\r\n\x1a");
    CHECK(!stageDocument(other, png, photos) && fs::is_empty(other));
    for (auto file : {png, root / "pic.jpg", root / "photo.JPEG"}) {
        std::string content = file == png ? "\x89PNG\r\n\x1a\n" : "\xff\xd8\xff";
        content.append(80000, 'x');
        CHECK(std::ofstream(file, std::ios::binary) << content);
        auto picked = stageDocument(home, file, photos);
        CHECK(picked && picked->starts_with(prefix));
        auto copy = box / ("r" + picked->substr(prefix.size(), 16)) / file.filename();
        CHECK(bytes(copy) == content && bytes(file) == content);
        CHECK(SetFileAttributesW(copy.c_str(), FILE_ATTRIBUTE_NORMAL));
    }
    CHECK(stageDocuments(other, {png, root / "pic.jpg"}, {IUWP_PHOTO_TYPES, true, true}).empty());
    CHECK(importDocuments(other, {png, root / "pic.jpg"}, {}, true).empty() && fs::is_empty(other));
    CHECK(std::ofstream(source, std::ios::binary) << "\x89PNG\r\n\x1a\n");
    CHECK(!stageDocument(other, source, photos) && fs::is_empty(other));
    fs::resize_file(png, IUWP_PHOTO_MAX_BYTES + 1);
    CHECK(!stageDocument(other, png, photos) && fs::is_empty(other));
    // Test the inclusive upper limit without copying a 64 MiB fixture.
    fs::resize_file(png, IUWP_PHOTO_MAX_BYTES);
    int cancelled = 0;
    CHECK(!stageDocument(other, png, photos, [&] { return ++cancelled == 1; }));
    CHECK(cancelled == 1 && fs::is_empty(other));
    std::puts("Inbox tests passed");
    return 0;
}
