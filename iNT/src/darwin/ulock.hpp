// SPDX-License-Identifier: GPL-3.0-or-later
// Darwin ulocks, following XNU sys_ulock.c and iDroid kernel/bsd.cpp.
// Guest threads share one virtual CPU. A host futex wait would also stop the owner.
#pragma once
#include "../ipc/ports.hpp"
#include "../runtime/types.hpp"
#include "../runtime/deadline.hpp"
#include <chrono>
#include <list>
#include <map>
#include <vector>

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
    struct ConditionWait {
        size_t thread;
        uint64_t address;
        uint32_t port, generation;
        Time expires;
    };
    std::list<ConditionWait> conditions;
    struct Mutex {
        struct Ticket { size_t thread; uint32_t generation; };
        std::vector<Ticket> queue;
        bool firstFit;
        uint32_t grants = 0, reserved = 0;

        explicit Mutex(bool policy) : firstFit(policy) {}
        uint32_t update(uint32_t incoming) const {
            // Generations occupy the upper 24 bits and wrap through zero.
            uint32_t highest = queue.empty() ? incoming : queue.front().generation;
            for (auto& entry : queue) {
                uint32_t distance = entry.generation - highest;
                if (distance < 0x80000000u) highest = entry.generation;
            }
            return highest | 3u; // PTH_RWL_KBIT | PTH_RWL_EBIT
        }
    };
    std::map<uint64_t, Mutex> mutexes;
    static Result failure(uint32_t op, uint32_t error) {
        return op & noErrno ? Result{0ull - error} : Result{error, true};
    }
    static Time limit(uint32_t op, uint64_t value) {
        using namespace std::chrono;
        if (!value) return Time::max();
        auto now = Clock::now();
        if (op & deadline) return machDeadline(value);
        if (value > uint64_t(duration_cast<nanoseconds>(Time::max() - now).count())) return Time::max();
        return now + duration_cast<Clock::duration>(nanoseconds(value));
    }
public:
    struct Completion { size_t thread; Result result; };
    std::deque<Completion> completed;
    bool blocking = false;

    // Private Darwin psynch mutexes. Like iDroid's MutexGrant, remember a
    // drop that raced ahead of the waiter. Darwin fairshare also requires
    // the exact ticket (libpthread kern/kern_synch.c). The guest performs
    // the ownership CAS, including retries when another first-fit locker wins.
    Result mutex(size_t thread, bool drop, const Args& a) {
        using namespace idroid::darwin;
        constexpr uint32_t mask = 0xffffff00u, increment = 0x100;
        constexpr size_t maxMutexes = 4096; // iDroid's per-process slot budget.
        uint64_t address = a[0];
        uint32_t generation = uint32_t(a[1]) & mask, flags = uint32_t(a[4]);
        bool firstFit = (flags & 0x1c0) == 0x80;
        if (!address) return {EINVAL_, true};
        if ((flags & 0x30) == 0x10) return {ENOTSUP_, true}; // Process-shared.
        if (mutexes.size() >= maxMutexes && !mutexes.contains(address)) return {ENOMEM_, true};
        auto it = mutexes.try_emplace(address, firstFit).first;
        auto& state = it->second;
        if (state.firstFit != firstFit) return {EINVAL_, true};
        auto& queue = state.queue;
        uint32_t result = 0;
        if (drop) {
            uint32_t next = (uint32_t(a[2]) + increment) & mask;
            auto waiter = queue.begin();
            if (!firstFit) {
                while (waiter != queue.end() && waiter->generation != next) ++waiter;
            }
            if (waiter != queue.end()) {
                completed.push_back({waiter->thread, {state.update(generation)}});
                queue.erase(waiter);
            } else {
                if ((!firstFit && state.grants) || state.grants == UINT32_MAX)
                    return {EINVAL_, true};
                ++state.grants;
                state.reserved = next;
            }
        } else if (state.grants && (firstFit || state.reserved == generation)) {
            --state.grants;
            result = state.update(generation);
        } else {
            for (auto& entry : queue)
                if (!firstFit && entry.generation == generation) return {EBUSY_, true};
            queue.push_back({thread, generation});
            blocking = true;
        }
        if (queue.empty() && !state.grants) mutexes.erase(it);
        return {result};
    }

    // Like iDroid's psynch_cvwait, compare U with libpthread's snapshot
    // before sleeping. A signal advances U before entering the kernel, so a
    // signal racing ahead of a waiter needs no separate prepost object.
    // EINTR makes _pthread_psynch_cond_wait settle S and relock the mutex.
    template<class P>
    Result condition(P& p, int number, const Args& a) {
        using namespace idroid::darwin;
        using namespace idroid::gen;
        constexpr uint32_t mask = 0xffffff00u;
        auto address = a[0];
        if (!address || address > UINT64_MAX - 36 || address % 4) return {EFAULT_, true};
        if (number == B_psynch_cvclrprepost) return {0};
        bool wait = number == B_psynch_cvwait;
        bool broadcast = number == B_psynch_cvbroad;
        uint32_t flags = uint32_t(a[wait ? 5 : broadcast ? 3 : 7]);
        if ((flags & 0x30) == 0x10) return {ENOTSUP_, true}; // Process-shared.
        uint32_t generation = uint32_t(a[1]) & mask;
        uint32_t settled = uint32_t(a[1] >> 32) & mask;
        if (int32_t(generation - settled) < 0 || (wait && generation == settled)) return {EINVAL_, true};

        // arm64 pthread_cond_s in libpthread src/types_internal.h and
        // COND_GETSEQ_ADDR in pthread_cond.c. Misaligned L/S move past U.
        uint32_t bits, current;
        if (!p.copyIn(address + 12, &bits, sizeof bits)) return {EFAULT_, true};
        auto useq = address + (bits & (1u << 29) ? 24 : 32);
        if (!p.copyIn(useq, &current, sizeof current)) return {EFAULT_, true};
        expire();
        if (wait) {
            constexpr uint64_t billion = 1000000000;
            auto fraction = a[7] & 0x3fffffffu; // XNU strips timeout flags.
            if (int64_t(a[6]) < 0 || fraction >= billion) return {EINVAL_, true};
            auto ns = a[6] > (UINT64_MAX - fraction) / billion ? UINT64_MAX : a[6] * billion + fraction;
            if (a[3]) {
                // pthread_mutex_droplock packed the L and U generations.
                auto result = mutex(p.current, true, {a[3], uint32_t(a[4]), a[4] >> 32, 0, flags});
                if (result.error) return result;
            }
            if (current != uint32_t(a[2])) return {EINTR_, true};
            conditions.push_back({p.current, address, p.ports.currentThread(), generation, limit(0, ns)});
            blocking = true;
            return {0};
        }
        auto eligible = [&](const ConditionWait& w) {
            return w.address == address && int32_t(generation - w.generation) >= 0;
        };
        if (!broadcast) {
            uint32_t target = uint32_t(a[3]);
            if (target && target != p.ports.currentThread() && std::none_of(p.threads.begin(), p.threads.end(),
                [&](const auto& t) { return t.port == target; })) return {ESRCH_, true};
            // libpthread kern_synch.c prefers old U + one ticket. A
            // waiter can enter the syscall out of order after taking L.
            uint32_t first = (uint32_t(a[2]) & mask) + 0x100u;
            if (!target && int32_t(generation - first) < 0) return {EINVAL_, true};
            auto match = conditions.end();
            bool older = false;
            for (auto it = conditions.begin(); it != conditions.end(); ++it) {
                if (!eligible(*it) || (target && it->port != target)) continue;
                if (int32_t(it->generation - first) < 0) older = true;
                else if (match == conditions.end() || int32_t(it->generation - match->generation) < 0)
                    match = it;
            }
            if (match != conditions.end()) {
                completed.push_back({match->thread, {EINTR_, true}});
                conditions.erase(match);
                return {0};
            }
            if (!target && !older) return {0};
            // Only older tickets or a missing target: promote to a
            // broadcast rather than orphaning the expected waiter. A
            // directed signal doesn't advance U in userspace, so publish
            // L as iDroid does. Guest syscalls run serially on this CPU.
            if (int32_t(generation - current) > 0 && !p.copyOut(useq, &generation, sizeof generation))
                return {EFAULT_, true};
        }
        for (auto it = conditions.begin(); it != conditions.end();) {
            if (!eligible(*it)) {
                ++it;
                continue;
            }
            completed.push_back({it->thread, {EINTR_, true}});
            it = conditions.erase(it);
        }
        return {0};
    }

    Time expire() {
        auto now = Clock::now();
        auto next = Time::max();
        for (auto it = conditions.begin(); it != conditions.end();) {
            if (it->expires <= now) {
                completed.push_back({it->thread, {idroid::darwin::ETIMEDOUT_, true}});
                it = conditions.erase(it);
            } else {
                next = std::min(next, it->expires);
                ++it;
            }
        }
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
