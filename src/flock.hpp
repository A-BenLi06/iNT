// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "kernel/darwin.h"
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace iuwp {
// XNU bsd/sys/fcntl.h: struct flock and the relative timespec in flocktimeout.
struct FileLock {
    int64_t start, length;
    int32_t pid;
    int16_t type, whence;
    int64_t sec, nsec;
};
static_assert(offsetof(FileLock, sec) == 24 && sizeof(FileLock) == 40);

// Advisory locks, as in iDroid kernel/bsd_lock.cpp and ioswine bsd.c. Win32
// LockFileEx would also deny ordinary I/O through other descriptors. Instead
// share intervals between desktop hosts in the same Windows logon session.
class FileLocks {
    enum : int16_t { readLock = 1, unlock = 2, writeLock = 3 };
    static constexpr uint64_t pastMax = uint64_t{1} << 63;
    struct Range {
        uint64_t first, limit;   // half-open, UINT64_MAX extends through EOF
        uint64_t birth, owner;   // owner zero denotes the process-wide locks
        DWORD pid;
        int32_t type;

        bool same(const Range& other) const {
            return pid == other.pid && birth == other.birth && owner == other.owner;
        }
        bool overlaps(const Range& other) const {
            return first < other.limit && other.first < limit;
        }
    };
    static constexpr size_t capacity = 512;
    struct Snapshot {
        uint32_t count;
        Range ranges[capacity];
    };
    struct Shared {
        LONG active;
        Snapshot snapshots[2];
    };
    // Both desktop architectures must agree on the named mapping layout.
    static_assert(sizeof(Range) == 40 && offsetof(Shared, snapshots) == 8 && offsetof(Snapshot, ranges) == 8);
    struct Table {
        HANDLE mutex = nullptr, section = nullptr;
        Shared* view = nullptr;
        ~Table() {
            if (view) UnmapViewOfFile(view);
            if (section) CloseHandle(section);
            if (mutex) CloseHandle(mutex);
        }
        bool open(const std::wstring& name) {
            mutex = CreateMutexW(nullptr, FALSE, (name + L"-mutex").c_str());
            if (!mutex) return false;
            section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), name.c_str());
            if (!section) return false;
            view = static_cast<Shared*>(MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, sizeof(Shared)));
            return view != nullptr;
        }
    };
    struct Guard {
        HANDLE mutex;
        ~Guard() { ReleaseMutex(mutex); }
    };
    using Ranges = std::vector<Range>;
    std::map<std::wstring, Table> tables;

    static uint64_t birthTime(HANDLE process) {
        FILETIME birth, exit, kernel, user;
        if (!GetProcessTimes(process, &birth, &exit, &kernel, &user)) return 0;
        return (uint64_t(birth.dwHighDateTime) << 32) | birth.dwLowDateTime;
    }
    const DWORD pid = GetCurrentProcessId();
    const uint64_t birth = birthTime(GetCurrentProcess());
    bool local(const Range& r) const { return r.pid == pid && r.birth == birth; }
    bool stale(const Range& r) const {
        if (r.pid == pid) return !local(r);
        HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r.pid);
        if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
        auto created = birthTime(process);
        bool stale = WaitForSingleObject(process, 0) == WAIT_OBJECT_0 || (created && created != r.birth);
        CloseHandle(process);
        return stale;
    }

    static std::wstring key(HANDLE file) {
        FILE_ID_INFO id{};
        if (!GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof id)) return {};
        std::wstring name = L"Local\\iUWP-records-1-" + std::to_wstring(id.VolumeSerialNumber) + L"-";
        constexpr wchar_t digits[] = L"0123456789abcdef";
        for (auto b : id.FileId.Identifier) {
            name += digits[b >> 4];
            name += digits[b & 15];
        }
        return name;
    }

    static int normalize(HANDLE file, const FileLock& fl, Range& r) {
        using namespace idroid::darwin;
        LARGE_INTEGER base{};
        switch (fl.whence) {
        case FILE_BEGIN: break;
        case FILE_CURRENT:
            if (!SetFilePointerEx(file, {}, &base, FILE_CURRENT)) return ESPIPE_;
            break;
        case FILE_END:
            if (!GetFileSizeEx(file, &base)) return EIO_;
            break;
        default: return EINVAL_;
        }
        if (base.QuadPart < 0 || fl.start > INT64_MAX - base.QuadPart) return EOVERFLOW_;
        int64_t start = base.QuadPart + fl.start;
        if (start < 0 || fl.length < -start) return EINVAL_;
        if (fl.length > 0 && fl.length - 1 > INT64_MAX - start) return EOVERFLOW_;
        if (fl.length < 0) {
            r.first = start + fl.length;
            r.limit = start;
        } else {
            r.first = start;
            r.limit = fl.length ? r.first + fl.length : UINT64_MAX;
        }
        return 0;
    }

    // Preserve both tails of a partially replaced lock. Merge adjacent
    // regions so GETLK reports the complete blocking interval.
    static void replace(Ranges& entries, const Range& wanted) {
        Ranges next;
        for (auto r : entries) {
            if (!r.same(wanted) || !r.overlaps(wanted)) {
                next.push_back(r);
                continue;
            }
            if (r.first < wanted.first) {
                auto left = r;
                left.limit = wanted.first;
                next.push_back(left);
            }
            if (wanted.limit < pastMax && wanted.limit < r.limit) {
                r.first = wanted.limit;
                next.push_back(r);
            }
        }
        if (wanted.type != unlock) next.push_back(wanted);
        std::sort(next.begin(), next.end(), [](const Range& a, const Range& b) {
            return std::tie(a.pid, a.owner, a.first) < std::tie(b.pid, b.owner, b.first);
        });
        entries.clear();
        for (auto r : next) {
            if (!entries.empty() && entries.back().same(r) &&
                entries.back().type == r.type && entries.back().limit == r.first)
                entries.back().limit = r.limit;
            else entries.push_back(r);
        }
    }

    // Publish a complete snapshot at once. An abandoned mutex can be
    // recovered even if its previous owner exited during a lock split.
    template<class Action>
    int update(Table& table, bool& held, Action action) {
        using namespace idroid::darwin;
        auto status = WaitForSingleObject(table.mutex, 5000);
        if (status != WAIT_OBJECT_0 && status != WAIT_ABANDONED) return ENOLCK_;
        Guard guard{table.mutex};
        auto active = InterlockedCompareExchange(&table.view->active, 0, 0);
        if (active != 0 && active != 1) return EIO_;
        const auto& current = table.view->snapshots[active];
        size_t count = current.count;
        if (count > capacity) return EIO_;
        Ranges entries(current.ranges, current.ranges + count);
        for (const auto& r : entries)
            if (!r.pid || !r.birth || r.first >= pastMax || r.limit <= r.first ||
                (r.limit > pastMax && r.limit != UINT64_MAX) ||
                (r.type != readLock && r.type != writeLock)) return EIO_;
        std::erase_if(entries, [&](const Range& r) { return stale(r); });
        if (int error = action(entries)) return error;
        if (entries.size() > capacity) return ENOLCK_;
        held = std::any_of(entries.begin(), entries.end(), [&](const Range& r) { return local(r); });
        auto& next = table.view->snapshots[1 - active];
        std::copy(entries.begin(), entries.end(), next.ranges);
        next.count = uint32_t(entries.size());
        InterlockedExchange(&table.view->active, 1 - active);
        return 0;
    }

    bool release(Table& table, uint64_t owner, bool last = true) {
        bool held = true;
        update(table, held, [&](Ranges& entries) {
            std::erase_if(entries, [&](const Range& r) {
                return local(r) && (!owner || !r.owner || (last && r.owner == owner));
            });
            return 0;
        });
        return held;
    }

public:
    FileLocks() = default;
    FileLocks(const FileLocks&) = delete;
    FileLocks& operator=(const FileLocks&) = delete;
    ~FileLocks() {
        for (auto& [name, table] : tables) release(table, 0);
    }
    static constexpr size_t size(uint32_t cmd) {
        if (cmd == 10 || cmd == 93) return sizeof(FileLock);
        return (cmd >= 7 && cmd <= 9) || (cmd >= 90 && cmd <= 92) ? offsetof(FileLock, sec) : 0;
    }

    // A close always drops process locks. OFD locks survive until the
    // last duplicate referencing this open file description closes.
    void close(HANDLE file, bool last = true) {
        if (tables.empty() || !file) return;
        auto it = tables.find(key(file));
        if (it != tables.end() && !release(it->second, uintptr_t(file), last)) tables.erase(it);
    }

    int control(HANDLE file, bool readable, bool writable, uint32_t cmd, FileLock& fl,
                const std::function<bool()>& cancelled = {}) {
        using namespace idroid::darwin;
        using namespace std::chrono;
        bool get = cmd == 7 || cmd == 92;
        bool timed = cmd == 10 || cmd == 93;
        if (!size(cmd) || (fl.type != readLock && fl.type != writeLock && fl.type != unlock)) return EINVAL_;
        if (timed && (fl.sec < 0 || fl.nsec < 0 || fl.nsec >= 1000000000)) return EINVAL_;
        if (!get && ((fl.type == readLock && !readable) || (fl.type == writeLock && !writable))) return EBADF_;
        if (!file || GetFileType(file) != FILE_TYPE_DISK) return EBADF_;
        Range wanted{0, 0, birth, cmd >= 90 ? uintptr_t(file) : 0, pid, fl.type};
        if (int error = normalize(file, fl, wanted)) return error;
        auto name = key(file);
        if (name.empty() || !birth) return ENOLCK_;
        auto [it, fresh] = tables.try_emplace(name);
        auto& table = it->second;
        if (fresh && !table.open(name)) {
            tables.erase(it);
            return ENOLCK_;
        }
        bool held = !fresh;
        auto start = steady_clock::now();
        int result;
        for (;;) {
            result = update(table, held, [&](Ranges& entries) -> int {
                const Range* block = nullptr;
                for (const auto& r : entries) {
                    if (wanted.same(r) || !wanted.overlaps(r)) continue;
                    if (r.type != writeLock && wanted.type != writeLock) continue;
                    // The host runs guest threads serially. It cannot wait
                    // indefinitely for another guest thread on this CPU.
                    if (wanted.type != unlock && (cmd == 9 || cmd == 91) && local(r)) return EDEADLK_;
                    if (!block || r.first < block->first) block = &r;
                }
                if (get) {
                    fl.type = unlock;
                    if (block) {
                        fl.type = int16_t(block->type);
                        fl.whence = FILE_BEGIN;
                        fl.start = int64_t(block->first);
                        auto length = block->limit - block->first;
                        fl.length = block->limit == UINT64_MAX || length >= pastMax ? 0 : int64_t(length);
                        fl.pid = block->owner ? -1 : int32_t(block->pid);
                    }
                    return 0;
                }
                if (wanted.type != unlock && block) return EAGAIN_;
                replace(entries, wanted);
                return 0;
            });
            if (result != EAGAIN_ || cmd == 8 || cmd == 90) break;
            if (cancelled && cancelled()) { result = EINTR_; break; }
            if (timed) {
                auto elapsed = steady_clock::now() - start;
                auto whole = duration_cast<seconds>(elapsed);
                if (whole.count() > fl.sec || (whole.count() == fl.sec && elapsed - whole >= nanoseconds(fl.nsec))) {
                    result = ETIMEDOUT_;
                    break;
                }
            }
            Sleep(1);
        }
        if (!held) tables.erase(it);
        return result;
    }
};
} // namespace iuwp
