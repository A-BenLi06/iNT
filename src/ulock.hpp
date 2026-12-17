// SPDX-License-Identifier: GPL-3.0-or-later
// Darwin ulocks, following XNU sys_ulock.c and iDroid kernel/bsd.cpp.
// Guest threads share one virtual CPU. A host futex wait would also stop the owner.
#pragma once
#include "ports.hpp"
#include "files.hpp"
#include <chrono>
#include <list>

namespace iuwp {
class Ulocks {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    static constexpr unsigned noErrno = 0x01000000, deadline = 0x02000000;
    static constexpr unsigned all = 0x100, specific = 0x200, nonOwner = 0x400;
    struct Wait {
        size_t thread;
        uint64_t address;
        uint32_t op, port, owner;
        Time expires;
    };
    std::list<Wait> waits;
    static Result failure(uint32_t op, uint32_t error) {
        return op & noErrno ? Result{0ull - error} : Result{error, true};
    }
    static Time limit(uint32_t op, uint64_t value) {
        using namespace std::chrono;
        if (!value) return Time::max();
        auto now = Clock::now();
        if (op & deadline) {
            auto ticks = idroid::commpage::absolute_time();
            if (value <= ticks) return now;
            if (value - ticks > uint64_t(duration_cast<idroid::commpage::Ticks>(Time::max() - now).count()))
                return Time::max();
            return now + duration_cast<Clock::duration>(idroid::commpage::Ticks(value - ticks));
        }
        if (value > uint64_t(duration_cast<nanoseconds>(Time::max() - now).count())) return Time::max();
        return now + duration_cast<Clock::duration>(nanoseconds(value));
    }
public:
    struct Completion { size_t thread; Result result; };
    std::deque<Completion> completed;
    bool blocking = false;

    Time expire() {
        auto now = Clock::now();
        auto next = Time::max();
        for (auto it = waits.begin(); it != waits.end();) {
            if (it->expires <= now) {
                completed.push_back({it->thread, failure(it->op, idroid::darwin::ETIMEDOUT_)});
                it = waits.erase(it);
            } else {
                next = std::min(next, it->expires);
                ++it;
            }
        }
        return next;
    }
    template<class P>
    Result syscall(P& p, int number, const Args& a) {
        using namespace idroid::darwin;
        using namespace idroid::gen;
        auto op = uint32_t(a[0]), type = op & 0xff;
        auto address = a[1];
        bool wake = number == B_ulock_wake;
        unsigned allowed = wake ? all | specific | nonOwner : deadline | 0x70000;
        if ((op & ~(0xff | noErrno | allowed)) || !address || !type || type > 6)
            return failure(op, EINVAL_);
        if (type == 4) return failure(op, ENOTSUP_); // interprocess unfair lock
        auto width = type >= 5 ? 8u : 4u;
        if (address % width) return failure(op, EINVAL_);
        expire();
        auto self = p.ports.currentThread();
        auto otherThread = [&](uint32_t name) {
            if (!name || name == self) return false;
            for (size_t i = 0; i < p.threads.size(); ++i)
                if (i != p.current && p.threads[i].port == name) return true;
            return false;
        };
        size_t count = 0;
        for (auto& wait : waits) {
            if (wait.address != address) continue;
            if ((wait.op & 255) != type) return failure(op, 33); // EDOM
            ++count;
        }
        if (!wake) {
            uint64_t actual = 0;
            if (!p.copyIn(address, &actual, width)) return failure(op, EFAULT_);
            if (actual != a[2]) return {count};
            uint32_t owner = 0;
            if (type == 2) {
                owner = uint32_t(actual) | 3u;
                if (owner != UINT32_MAX && !otherThread(owner)) return failure(op, EOWNERDEAD_);
                for (auto& w : waits)
                    if (w.address == address) w.owner = owner;
            }
            uint64_t ns = number == B_ulock_wait ? uint64_t(uint32_t(a[3])) * 1000 : a[3];
            waits.push_back({p.current, address, op, self, owner, limit(op, ns)});
            blocking = true;
            return {0}; // The scheduler supplies the final result on resumption.
        }
        if ((op & specific) && ((op & all) || type == 2)) return failure(op, EINVAL_);
        if ((op & nonOwner) && type != 2) return failure(op, EINVAL_);
        if ((op & specific) && !otherThread(uint32_t(a[2]))) return failure(op, ESRCH_);
        if (!count) return failure(op, ENOENT_);
        if (type == 2 && !(op & all)) {
            // XNU hands ownership to the woken waiter. A later release by that
            // thread must be able to wake the remaining waiters on this lock.
            auto priority = [&](size_t index) { return p.threads[index].qos & 0x3fff; };
            auto first = waits.end();
            for (auto it = waits.begin(); it != waits.end(); ++it) {
                if (it->address != address) continue;
                if (it->owner != self && !(op & nonOwner)) return {0};
                if (first == waits.end() || priority(it->thread) > priority(first->thread)) first = it;
            }
            for (auto& w : waits)
                if (w.address == address) w.owner = first->port;
            completed.push_back({first->thread, {count - 1}});
            waits.erase(first);
            return {0};
        }
        bool woke = false;
        for (auto it = waits.begin(); it != waits.end();) {
            if (it->address != address || ((op & specific) && it->port != uint32_t(a[2]))) {
                ++it;
                continue;
            }
            if (type == 2 && it->owner != self && !(op & nonOwner)) return {0};
            completed.push_back({it->thread, {--count}});
            woke = true;
            it = waits.erase(it);
            if (!(op & all)) break;
        }
        return woke ? Result{0} : failure(op, EALREADY_);
    }
};
} // namespace iuwp
