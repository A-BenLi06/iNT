// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/vfs/flock.hpp"
#include <cstdio>
#include <cstdlib>
#include <filesystem>

using namespace idroid::darwin;
using namespace iuwp;
namespace fs = std::filesystem;

#define CHECK(test) do { if (!(test)) { std::fprintf(stderr, "Lock check failed at %d: %s\n", __LINE__, #test); return 1; } } while (false)

static constexpr int16_t readLock = 1, unlock = 2, writeLock = 3;
static FileLock range(int64_t start, int64_t length, int16_t type = writeLock, int16_t whence = FILE_BEGIN) {
    return {start, length, 0, type, whence, 0, 0};
}

struct Handle {
    HANDLE value;
    operator HANDLE() const { return value; }
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};
static Handle openFile(DWORD disposition) {
    return {CreateFileW(L"data", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, disposition, 0, nullptr)};
}

static int child(const char* ready, const char* release) {
    Handle file = openFile(OPEN_EXISTING);
    FileLocks locks;
    auto r = range(1000, 2);
    CHECK(locks.control(file, true, true, 8, r) == 0);
    CHECK(SetEvent(HANDLE(std::strtoull(ready, nullptr, 10))));
    CHECK(WaitForSingleObject(HANDLE(std::strtoull(release, nullptr, 10)), 5000) == WAIT_OBJECT_0);
    ExitProcess(0); // skip destructors; the surviving host must reclaim the record
}

static int processes(FileLocks& locks, HANDLE file) {
    SECURITY_ATTRIBUTES attrs{sizeof attrs, nullptr, TRUE};
    Handle ready{CreateEventW(&attrs, TRUE, FALSE, nullptr)};
    Handle release{CreateEventW(&attrs, TRUE, FALSE, nullptr)};
    CHECK(ready && release);
    wchar_t exe[32768];
    CHECK(GetModuleFileNameW(nullptr, exe, 32768));
    auto cmd = L"\"" + std::wstring(exe) + L"\" " + std::to_wstring(uintptr_t(ready.value)) +
               L" " + std::to_wstring(uintptr_t(release.value));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(exe, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi));
    Handle process{pi.hProcess}, thread{pi.hThread};
    CHECK(WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0);
    auto request = range(1001, 1, readLock);
    CHECK(locks.control(file, true, true, 7, request) == 0);
    CHECK(request.type == writeLock && request.pid == int32_t(pi.dwProcessId));
    CHECK(request.start == 1000 && request.length == 2);
    CHECK(locks.control(file, true, true, 8, request) == EAGAIN_);
    CHECK(locks.control(file, true, true, 9, request, [] { return true; }) == EINTR_);
    request.sec = 3;
    bool waited = false;
    CHECK(locks.control(file, true, true, 10, request, [&] {
        waited = SetEvent(release);
        return false;
    }) == 0);
    CHECK(waited && WaitForSingleObject(process, 5000) == WAIT_OBJECT_0);
    DWORD code;
    CHECK(GetExitCodeProcess(process, &code) && !code);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 3) return child(argv[1], argv[2]);
    static_assert(FileLocks::size(7) == 24 && FileLocks::size(90) == 24 && FileLocks::size(10) == 40 &&
                  FileLocks::size(93) == 40 && !FileLocks::size(3));
    struct Directory {
        fs::path root, saved = fs::current_path();
        ~Directory() {
            std::error_code ec;
            fs::current_path(saved, ec);
            fs::remove_all(root, ec);
        }
    };
    auto root = fs::temp_directory_path() / (L"iUWP-locks-" + std::to_wstring(GetCurrentProcessId()));
    CHECK(fs::create_directory(root));
    Directory cleanup{root};
    fs::current_path(root);
    Handle a = openFile(CREATE_NEW), b = openFile(OPEN_EXISTING);
    CHECK(a != INVALID_HANDLE_VALUE && b != INVALID_HANDLE_VALUE);
    FileLocks locks;
    auto set = [&](HANDLE h, uint32_t cmd, FileLock req) { return locks.control(h, true, true, cmd, req); };
    auto r = range(120, 1);
    r.sec = 30;
    CHECK(set(a, 93, r) == 0);
    r.sec = 0;
    r.nsec = 10000000;
    auto start = std::chrono::steady_clock::now();
    CHECK(set(b, 93, r) == ETIMEDOUT_);
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(10));
    CHECK(set(b, 91, r) == EDEADLK_);
    CHECK(set(b, 90, r) == EAGAIN_);
    CHECK(set(a, 90, range(120, 1, unlock)) == 0);
    CHECK(set(b, 93, r) == 0);
    r.nsec = 1000000000;
    CHECK(set(a, 93, r) == EINVAL_);
    CHECK(set(nullptr, 90, r) == EBADF_);
    CHECK(locks.control(a, true, false, 90, r) == EBADF_);
    CHECK(set(a, 90, range(INT64_MAX, 2)) == EOVERFLOW_);
    CHECK(set(a, 90, range(0, -1)) == EINVAL_);
    CHECK(set(a, 90, range(0, 0, 99)) == EINVAL_);
    CHECK(set(b, 90, range(0, 0, unlock)) == 0);

    // Drive two independent OFD readers and a failed upgrade. Downgrading
    // the middle of a write lock leaves two disjoint write intervals.
    CHECK(set(a, 90, range(1, 10, readLock)) == 0);
    CHECK(set(b, 90, range(1, 10, readLock)) == 0);
    CHECK(set(a, 90, range(1, 10)) == EAGAIN_);
    CHECK(set(b, 90, range(1, 10, unlock)) == 0);
    CHECK(set(a, 90, range(1, 10)) == 0);
    CHECK(set(a, 90, range(7, -2, readLock)) == 0);
    r = range(2, 1);
    CHECK(locks.control(b, true, true, 92, r) == 0);
    CHECK(r.type == writeLock && r.start == 1 && r.length == 4 && r.pid == -1);
    r = range(7, 1);
    CHECK(locks.control(b, true, true, 92, r) == 0);
    CHECK(r.type == writeLock && r.start == 7 && r.length == 4);
    CHECK(set(b, 90, range(5, 2, readLock)) == 0);
    CHECK(set(b, 90, range(5, 2, unlock)) == 0);
    CHECK(set(a, 90, range(5, 2)) == 0);
    r = range(5, 2);
    CHECK(locks.control(b, true, true, 92, r) == 0 && r.start == 1 && r.length == 10);

    // Ordinary file access remains possible, including via the non-owner.
    DWORD count;
    CHECK(WriteFile(b, "0123456789", 10, &count, nullptr) && count == 10);
    CHECK(set(b, 90, range(-1, 1, writeLock, FILE_CURRENT)) == EAGAIN_);
    CHECK(set(b, 90, range(1, 0, writeLock, FILE_END)) == 0);
    r = range(12, 1);
    CHECK(locks.control(a, true, true, 92, r) == 0 && r.start == 11 && !r.length);
    CHECK(set(a, 90, range(1, 10, unlock)) == 0);
    CHECK(set(b, 90, range(11, 0, unlock)) == 0);

    // Closing a third descriptor releases process locks but leaves OFD
    // locks acquired on the first descriptor alone.
    CHECK(set(a, 90, range(100, 1)) == 0);
    CHECK(set(a, 8, range(100, 1)) == EAGAIN_);
    CHECK(set(a, 8, range(101, 1)) == 0);
    CHECK(set(b, 8, range(101, 1)) == 0);
    r = range(101, 1);
    CHECK(locks.control(b, true, true, 7, r) == 0 && r.type == unlock);
    CHECK(set(b, 90, range(101, 1)) == EAGAIN_);
    {
        Handle other = openFile(OPEN_EXISTING);
        locks.close(other);
    }
    CHECK(set(b, 90, range(101, 1)) == 0);
    CHECK(set(b, 90, range(100, 1)) == EAGAIN_);
    locks.close(a);
    CHECK(set(b, 90, range(100, 1)) == 0);
    CHECK(processes(locks, b) == 0);

    // Replacing a file creates an independent namespace at the old path.
    fs::rename("data", "retained");
    Handle replacement = openFile(CREATE_NEW);
    CHECK(set(replacement, 90, range(100, 1)) == 0);
    CHECK(set(a, 90, range(100, 1)) == EAGAIN_);
    locks.close(replacement);
    locks.close(b);

    // A failed split at capacity must preserve the original interval.
    for (int i = 0; i < 512; ++i) CHECK(set(a, 90, range(4 * i, 3)) == 0);
    CHECK(set(a, 90, range(1, 1, unlock)) == ENOLCK_);
    CHECK(set(b, 90, range(1, 1)) == EAGAIN_);
    CHECK(set(a, 90, range(0, 0, unlock)) == 0);
    CHECK(set(b, 90, range(1, 1)) == 0);
    locks.close(b);
    std::puts("File lock tests passed");
    return 0;
}
