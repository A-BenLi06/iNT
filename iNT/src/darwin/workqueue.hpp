// SPDX-License-Identifier: GPL-3.0-or-later
// Workqueue upcalls, user events and timers adapted from iDroid kernel/threads.cpp
// and kernel/kevent.cpp for a cooperatively scheduled Darwin process.
#pragma once
#include "../ipc/ports.hpp"
#include "../vfs/files.hpp"
#include "../vfs/vnode.hpp"
#include "kernel/commpage.h"
#include <list>
#include <optional>
#include <set>
#include <utility>

namespace iuwp {
class Workqueue {
public:
    struct Event {
        uint64_t ident;
        int16_t filter;
        uint16_t flags;
        uint32_t qos;
        uint64_t udata;
        uint32_t fflags, xflags;
        int64_t data;
        uint64_t ext[4];
    };
    static_assert(sizeof(Event) == 72);
    struct Request {
        uint32_t priority;
        bool manager;
        std::vector<Event> events;
        uint64_t loop = 0;
    };

private:
    static constexpr uint32_t manager = 0x02000000, cooperative = 0x08000000,
                              schedPriority = 0x20000000, overcommit = 0x80000000;
    enum : uint16_t {
        add = 1, remove = 2, enable = 4, disable = 8, oneshot = 16, clear = 32,
        receipt = 64, dispatch = 128, specific = 256, dispatch2 = dispatch | specific,
        vanished = 0x200, eventError = 0x4000
    };
    static constexpr uint32_t trigger = 0x01000000, dataMask = 0x00ffffff;
    static constexpr int16_t proc = -5; // EVFILT_PROC
    static constexpr uint32_t noteExit = 0x80000000, noteFork = 0x40000000,
                              noteExec = 0x20000000, noteExitStatus = 0x04000000;
    struct Config {
        uint32_t version, flags;
        uint64_t serialOffset, labelOffset;
    } config{};
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    struct SyncWait { size_t thread; uint64_t output; uint32_t written; };
    struct Note {
        Event event;
        bool enabled, active, deleting;
        uint64_t loop;
        Time deadline = Time::max();
        Clock::duration interval{};
        std::optional<SyncWait> waiter{};
        std::shared_ptr<VnodeWatch> watch{};
        uint32_t observed = 0, pending = 0;
        int64_t bytes = 0;
        bool gone = false, eof = false;
        bool network() const { return event.filter == -1 || event.filter == -2 || event.filter == -13; }
        void exited(int status) {
            // XNU filt_procevent records the raw wait status under NOTE_PDATAMASK.
            // Keep subscription bits separate from observed child transitions.
            pending |= event.fflags & (noteExit | noteExitStatus);
            event.data = (event.fflags & noteExitStatus) ? (uint32_t(status) & 0x000fffff) : 0;
            event.flags |= oneshot | 0x8000; // EV_EOF
            active = true;
            deadline = Clock::now();
        }
    };
    struct Worker { uint32_t priority, eventClass; uint64_t loop; };
    std::map<size_t, Worker> running;
    // Both schedulers put the returning worker at the front of the idle
    // queue. A stack reply must re-enter that worker before any new job.
    struct StackReply { size_t worker; Request request; };
    std::optional<StackReply> stackReply;
    std::list<Note> notes;
    std::multimap<uint32_t, uint32_t, std::greater<>> requests;
    bool opened = false, returning = false;
    uint32_t managerPriority = 0;

    // An explicit workloop has a user reference even before the first note.
    std::set<uint64_t> explicitLoops;
    bool loopExists(uint64_t loop) const {
        return explicitLoops.contains(loop) ||
            std::any_of(notes.begin(), notes.end(), [&](auto& n) { return n.loop == loop; }) ||
            std::any_of(running.begin(), running.end(), [&](auto& w) { return w.second.loop == loop; });
    }

    template<class P>
    Result controlLoop(P& p, const Args& a) {
        using namespace idroid::darwin;
        // XNU bsd/pthread/workqueue_syscalls.h, packed kqueue_workloop_params.
        struct Params {
            uint32_t version, flags;
            uint64_t id;
            uint32_t priority, policy, percent, refill, intervalPort;
        } v{};
        constexpr size_t wireSize = offsetof(Params, intervalPort) + sizeof(uint32_t);
        static_assert(wireSize == 36);
        if (a[3] < sizeof(v.version)) return {EINVAL_, true};
        if (!p.copyIn(a[2], &v, std::min<uint64_t>(wireSize, a[3]))) return {EFAULT_, true};
        if (v.version != a[3] || !v.id || v.id == UINT64_MAX) return {EINVAL_, true};
        if (p.ports.trace) std::fprintf(stderr, " workloop(id=%llx flags=%x pri=%u policy=%u)",
            (unsigned long long)v.id, v.flags, v.priority, v.policy);
        if (a[0] == 2) {
            if (explicitLoops.erase(v.id)) return {0};
            return {uint64_t(loopExists(v.id) ? EINVAL_ : ENOENT_), true};
        }
        if (a[0] != 1 || !v.flags) return {EINVAL_, true};
        if ((v.flags & 1) && (!v.priority || v.priority > 63)) return {EINVAL_, true};
        if ((v.flags & 2) && v.policy != 1 && v.policy != 2 && v.policy != 4) return {EINVAL_, true};
        if ((v.flags & 4) && (!v.percent || v.percent > 100 || !v.refill || v.refill > 0xffffff))
            return {EINVAL_, true};
        // The cooperative scheduler accepts priority/policy hints only.
        if (v.flags & ~3u) return {ENOTSUP_, true};
        if (loopExists(v.id)) return {EEXIST_, true};
        if (explicitLoops.size() >= 4096) return {EAGAIN_, true};
        explicitLoops.insert(v.id);
        return {0};
    }

    // Match XNU _pthread_priority_thread_qos. Each class has one bit,
    // the least significant set class wins. No QoS means the event manager.
    static uint32_t qos(uint32_t pp) {
        if (pp & (manager | schedPriority)) return 0;
        auto bits = pp & 0x3f00u;
        return bits & (0u - bits);
    }
    static uint32_t eventClass(uint32_t pp) {
        auto q = qos(pp);
        return q ? q : manager;
    }

    // XNU takes a single wall-clock sample for absolute calendar timers.
    // After registration, deadlines and all other waits use the same clock.
    static uint32_t armTimer(Note& n) {
        using namespace std::chrono;
        using namespace idroid::commpage;
        using namespace idroid::darwin;
        auto& e = n.event;
        constexpr uint32_t absolute = 8, leeway = 16, machTime = 256;
        uint64_t unit;
        switch (e.fflags & (7 | machTime)) {
        case 0: unit = 1000000; break;
        case 1: unit = 1000000000; break;
        case 2: unit = 1000; break;
        case 4: unit = 1; break;
        case machTime: unit = 0; break;
        default: return EINVAL_;
        }
        if ((e.fflags & leeway) && unit && e.ext[1] > UINT64_MAX / unit) return ERANGE_;
        auto now = Clock::now();
        auto input = uint64_t(e.data);
        if (e.fflags & absolute) e.flags |= oneshot;
        else if (e.data < 0) input = 0;
        e.flags |= clear;
        uint64_t delay;
        auto room = uint64_t(duration_cast<nanoseconds>(Time::max() - now).count());
        if (unit) {
            if (input > UINT64_MAX / unit) return ERANGE_;
            delay = input * unit;
            if (e.fflags & absolute) {
                auto wall = uint64_t(duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count());
                delay -= std::min(wall, delay);
            }
        } else {
            if (e.fflags & absolute) {
                auto ticks = uint64_t(duration_cast<Ticks>(now.time_since_epoch()).count());
                input -= std::min(ticks, input);
            }
            // Divide first to avoid overflowing on long Mach deadlines.
            if (input / kTimebaseDenom > room / kTimebaseNumer) return ERANGE_;
            delay = input / kTimebaseDenom * kTimebaseNumer +
                    (input % kTimebaseDenom * kTimebaseNumer + kTimebaseDenom - 1) / kTimebaseDenom;
        }
        if (delay > room) return ERANGE_;
        auto interval = ceil<Clock::duration>(nanoseconds(delay));
        n.deadline = now + interval;
        if (!(e.fflags & absolute)) n.interval = interval;
        return 0;
    }

    template<class P>
    static uint32_t inspectQueue(P& p, const Event& e, bool& owned) {
        if (!e.ext[1]) return 0;
        uint64_t value;
        if (!p.copyIn(e.ext[1], &value, sizeof value)) return idroid::darwin::EFAULT_;
        if ((value ^ e.ext[3]) & e.ext[2]) return 70; // ESTALE
        owned = (uint32_t(value) & ~3u) != 0;
        return 0;
    }

    // Like XNU filt_wlattach/filt_wltouch, these disabled notes are keyed by
    // the waiter, not the workloop itself. They never request a worker upcall.
    template<class P>
    uint32_t syncChange(P& p, uint64_t loop, Event e, std::list<Note>::iterator it,
                        const SyncWait *continuation) {
        using namespace idroid::darwin;
        constexpr uint32_t wait = 4, wake = 8, updateQos = 0x10, endOwner = 0x20,
                           discover = 0x80, ignoreStale = 0x100, intermediate = 0x200;
        bool dropping = e.flags & remove, waiting = e.fflags & wait;
        if (e.ident == loop || (e.fflags & updateQos) ||
            (waiting && (e.fflags & endOwner)) || (dropping && (e.fflags & discover)) ||
            (!dropping && (e.flags & enable) && !(e.flags & disable))) return EINVAL_;
        if (it == notes.end()) {
            if (dropping || !(e.flags & add)) return ENOENT_;
            if (!(e.flags & disable) || (e.fflags & endOwner)) return EINVAL_;
        }
        bool owned = false;
        if (auto status = inspectQueue(p, e, owned))
            return status == 70 && (e.fflags & ignoreStale) ? 0 : status;
        // iDroid apply_workloop: a child queue's intermediate owner is a
        // priority inheritance hint. It must not signal the owner's waiter.
        if (e.fflags & intermediate)
            return !waiting && (e.fflags & discover) ? 0 : EINVAL_;
        if (waiting && !dropping) {
            if (it != notes.end() && (it->event.fflags & wake)) return 0;
            if (it != notes.end() && it->waiter) return EXDEV_;
            if (!continuation) return ENOTSUP_;
        }
        if (it == notes.end()) {
            if (notes.size() >= 4096) return ENOMEM_;
            it = notes.insert(it, Note{e, false, false, false, loop});
        }
        if (waiting && !dropping) {
            it->event = e;
            it->waiter = *continuation;
            p.locks.blocking = true;
            return 0;
        }
        // A wake can precede its wait. Keep the wake bit until EV_DELETE.
        // Deleting an unwoken note also completes the blocked registration.
        if (it->waiter) {
            auto [thread, output, written] = *it->waiter;
            Result result{written};
            if (it->event.flags & receipt) {
                auto reply = it->event;
                reply.flags |= eventError;
                reply.data = 0;
                result = p.copyOut(output, &reply, sizeof reply) ?
                    Result{written + 1} : Result{EFAULT_, true};
            }
            p.locks.completed.push_back({thread, result});
            it->waiter.reset();
        }
        if (dropping) notes.erase(it);
        else it->event.fflags |= wake;
        return 0;
    }

    template<class P>
    uint32_t change(P& p, uint64_t loop, Event e, const SyncWait *continuation) {
        using namespace idroid::darwin;
        bool network = e.filter == -1 || e.filter == -2 || e.filter == -13;
        if (e.filter != -10 && e.filter != -8 && e.filter != -17 && e.filter != -7 &&
            e.filter != -4 && e.filter != proc && !network)
            return ENOTSUP_;
        auto it = std::find_if(notes.begin(), notes.end(), [&](const Note& n) {
            return n.loop == loop && n.event.filter == e.filter && n.event.ident == e.ident
                && !((n.event.flags ^ e.flags) & specific)
                && (!(e.flags & specific) || n.event.udata == e.udata);
        });
        if (e.filter == -17) { // EVFILT_WORKLOOP
            if (!loop) return EINVAL_;
            auto command = e.fflags & 0x8000000f;
            if (command == 4 || command == 8) return syncChange(p, loop, e, it, continuation);
            if (e.ident != loop) return EINVAL_;
            if (command != 1) return ENOTSUP_; // NOTE_WL_THREAD_REQUEST
            bool owned = false;
            auto status = inspectQueue(p, e, owned);
            if (status) return status == 70 && (e.fflags & 0x100) ? 0 : status;
            if (e.flags & remove) {
                if (it != notes.end()) notes.erase(it);
                return 0;
            }
            Note n{e, true, qos(e.qos) != 0, false, loop};
            if (it != notes.end()) *it = n;
            else {
                if (notes.size() >= 4096) return ENOMEM_;
                notes.push_back(n);
            }
            return 0;
        }
        if (e.flags & remove) {
            if (it == notes.end()) return ENOENT_;
            if ((e.flags & dispatch2) == dispatch2 && !(e.flags & enable) && !it->enabled) {
                it->deleting = true;
                return EINPROGRESS_;
            }
            notes.erase(it);
            return 0;
        }
        if (e.filter == proc && (e.flags & add)) {
            // launchd subscribes to all three transitions together. The child
            // table currently exposes exits only, so require NOTE_EXIT.
            if (!(e.fflags & noteExit) || (e.fflags & ~(noteExit | noteFork | noteExec | noteExitStatus)))
                return ENOTSUP_;
            if ((e.flags & vanished) && (e.flags & dispatch2) != dispatch2) return EINVAL_;
            if (e.ident > INT32_MAX || !p.hasChild(uint32_t(e.ident))) return ESRCH_;
            if (it == notes.end() && notes.size() >= 4096) return ENOMEM_;
            bool enabled = !(e.flags & disable) && (it == notes.end() || it->enabled || (e.flags & enable));
            e.flags = (e.flags & ~(add | enable | disable | receipt)) | clear;
            if (!qos(e.qos)) e.qos = manager;
            Note note{e, enabled, false, false, loop};
            note.deadline = Clock::now();
            if (it == notes.end()) notes.push_back(note);
            else *it = note;
            return 0;
        }
        if (e.filter == -4 && (e.flags & add)) { // EVFILT_VNODE
            if (!p.files.contains(e.ident)) return EBADF_;
            if ((e.flags & vanished) && (e.flags & dispatch2) != dispatch2) return EINVAL_;
            if (it == notes.end() && notes.size() >= 4096) return ENOMEM_;
            bool fresh = it == notes.end() || it->watch->gone;
            bool enabled = !(e.flags & disable) && (fresh || it->enabled || (e.flags & enable));
            e.flags &= ~(enable | disable | receipt);
            if (!qos(e.qos)) e.qos = manager;
            Note note{e, enabled, false, false, loop};
            if (auto error = p.vnodes.attach(p.files, e.ident, e.fflags, note.watch)) return error;
            if (!fresh) {
                it->watch->sample(p.files.vnodeHandle(e.ident), it->event.fflags, false);
                note.watch->pending |= it->watch->pending & e.fflags;
            }
            note.deadline = Clock::now() + VnodeWatch::interval;
            if (it == notes.end()) notes.push_back(std::move(note));
            else *it = std::move(note);
            return 0;
        }
        if (e.filter == -7 && (e.flags & add)) { // EVFILT_TIMER
            if (it == notes.end() && notes.size() >= 4096) return ENOMEM_;
            if (e.flags & vanished) return EINVAL_;
            if (it != notes.end() && ((it->event.fflags ^ e.fflags) & 8)) return EINVAL_;
            bool enabled = !(e.flags & disable) && (it == notes.end() || it->enabled || (e.flags & enable));
            e.flags &= ~(enable | disable | receipt);
            if (!qos(e.qos)) e.qos = manager;
            Note timer{e, enabled, false, false, loop};
            if (auto status = armTimer(timer)) return status;
            if (it == notes.end()) notes.push_back(timer);
            else *it = timer;
            return 0;
        }
        if (network && (e.flags & add)) {
            if (!p.files.contains(e.ident)) return EBADF_;
            if (p.files.necp(e.ident)) {
                if (e.filter != -1) return EINVAL_;
            } else if (!p.files.socket(e.ident)) return ENOTSUP_;
            if ((e.flags & vanished) && (e.flags & dispatch2) != dispatch2) return EINVAL_;
            if (it == notes.end() && notes.size() >= 4096) return ENOMEM_;
            bool enabled = !(e.flags & disable) && (it == notes.end() || it->enabled || (e.flags & enable));
            e.flags &= ~(enable | disable | receipt);
            if (!qos(e.qos)) e.qos = manager;
            Note n{e, enabled, false, false, loop};
            if (p.files.socket(e.ident)) n.deadline = Clock::now();
            if (it == notes.end()) notes.push_back(std::move(n));
            else *it = std::move(n);
            return 0;
        }
        bool activate = e.filter == -10 && (e.fflags & trigger);
        if (it == notes.end()) {
            if (!(e.flags & add)) return ENOENT_;
            if (notes.size() >= 4096) return ENOMEM_;
            if ((e.flags & vanished) && (e.flags & dispatch2) != dispatch2) return EINVAL_;
            if (e.filter == -8 && !p.ports.receivable(e.ident)) return ENOENT_;
            if (!qos(e.qos)) e.qos = manager;
            if (e.filter == -10) e.fflags &= dataMask;
            bool enabled = !(e.flags & disable);
            e.flags &= ~(enable | disable | receipt);
            notes.push_back({e, enabled, activate, false, loop});
            return 0;
        }
        auto& n = *it;
        if (e.flags & disable) n.enabled = false;
        else if (e.flags & enable) n.enabled = true;
        if (n.deleting || e.filter == -7) return 0;
        if (n.watch || e.filter == proc) {
            if (e.flags & enable) n.deadline = Clock::now(); // Include changes while disabled.
            return 0;
        }
        if (network) {
            if (e.flags & enable) {
                // NECP state changes synchronously in the guest. Only real
                // sockets need the host poll timer, including after rearm.
                n.deadline = p.files.socket(e.ident) ? Clock::now() : Time::max();
                if (e.filter != -13) n.observed = 0;
            }
            return 0;
        }
        if (e.filter == -8) {
            if (e.flags & add) {
                n.event.fflags = e.fflags;
                n.event.ext[0] = e.ext[0];
                n.event.ext[1] = e.ext[1];
            }
            return 0;
        }
        auto bits = e.fflags & dataMask;
        switch (e.fflags >> 30) {
        case 1: n.event.fflags &= bits; break;
        case 2: n.event.fflags |= bits; break;
        case 3: n.event.fflags = bits; break;
        }
        n.event.data = e.data;
        n.event.udata = e.udata;
        if (activate) n.active = true;
        return 0;
    }

    template<class P>
    Result changes(P& p, uint64_t input, uint32_t count, uint64_t output, uint32_t capacity,
                   uint64_t loop, bool errorsOnly = false, std::vector<Event>* stack = nullptr) {
        using namespace idroid::darwin;
        if (count > 4096 || capacity > INT32_MAX) return {EINVAL_, true};
        std::vector<Event> list(count);
        if (count && !p.copyIn(input, list.data(), count * sizeof(Event))) return {EFAULT_, true};
        uint32_t written = 0;
        for (auto& e : list) {
            // XNU can suspend registration only at the end of a change list
            // with KEVENT_FLAG_ERROR_EVENTS and room for one more receipt.
            SyncWait wait{p.current, output, written};
            bool canWait = errorsOnly && written < capacity && &e == &list.back();
            auto error = change(p, loop, e, canWait ? &wait : nullptr);
            if (p.ports.trace) std::fprintf(stderr,
                " change(id=%llx filter=%d flags=%x fflags=%x qos=%x err=%u)",
                (unsigned long long)e.ident, int(e.filter), e.flags, e.fflags, e.qos, error);
            if (p.locks.blocking) return {0};
            if (written < capacity && (error || (e.flags & receipt))) {
                e.flags |= eventError;
                e.data = error;
                if (stack) {
                    stack->push_back(e);
                } else {
                    if (!p.copyOut(output, &e, sizeof e)) return {EFAULT_, true};
                    output += sizeof e;
                }
                ++written;
            } else if (error) return {error, true};
        }
        return {written};
    }

    // Only one worker can service a given workqueue event bucket at a time.
    // Ordinary requests remain runnable while the callback processes its list.
    template<class P>
    static bool active(Note& n, P& p) {
        if (n.event.filter == proc && n.enabled && !n.deleting && !n.active) {
            if (auto status = p.childStatus(uint32_t(n.event.ident))) n.exited(*status);
            else n.deadline = Clock::now() + std::chrono::milliseconds(4);
        }
        if (n.network() && n.enabled && !n.deleting) {
            if (n.gone) return true;
            auto fd = n.event.ident;
            uint32_t state = 0;
            if (auto session = p.files.necp(fd)) state = session->unread();
            else if (auto socket = p.files.socket(fd)) {
                n.deadline = Clock::now() + std::chrono::milliseconds(4);
                state = socket->events(n.event.filter, n.event.fflags, n.event.data, n.bytes, n.eof);
            }
            // Like iDroid's kevent.cpp, report all requested SOCK levels
            // when a new bit appears. Recheck on collection: a busy bucket
            // may have allowed another guest thread to drain the socket.
            n.observed &= state;
            n.pending = state;
            bool edge = n.event.filter == -13 || (n.event.flags & (clear | dispatch | oneshot)) == clear;
            return edge ? (state & ~n.observed) != 0 : state != 0;
        }
        if (n.watch && n.enabled && !n.deleting) {
            auto now = Clock::now();
            if (n.deadline <= now && !n.watch->gone && !n.watch->deleted) {
                n.watch->sample(p.files.vnodeHandle(n.event.ident), n.event.fflags, false);
                n.deadline = now + VnodeWatch::interval;
            }
            return n.watch->pending || n.watch->gone;
        }
        if (n.event.filter == -17 && n.active) {
            bool owned = false;
            return !inspectQueue(p, n.event, owned) && !owned;
        }
        return n.enabled && (n.active || n.deleting || (n.event.filter == -7 && n.deadline <= Clock::now()) ||
               (n.event.filter == -8 && (p.ports.messageReady(n.event.ident) ||
               ((n.event.flags & vanished) && !p.ports.receivable(n.event.ident)))));
    }
    struct Bucket { uint32_t priority; uint64_t loop; };
    bool available(const Note& n) const {
        return std::none_of(running.begin(), running.end(), [&](auto& w) {
            return w.second.loop == n.loop && (n.loop || w.second.eventClass == eventClass(n.event.qos));
        });
    }
    template<class P>
    Bucket readyClass(P& p) {
        Bucket best{};
        for (auto& n : notes) {
            if (!active(n, p)) continue;
            auto c = eventClass(n.event.qos);
            if (c > best.priority && available(n)) best = {c, n.loop};
        }
        return best;
    }

public:
    // wait4 can reap the child before the queue is serviced or re-enabled.
    void childExited(uint32_t pid, int status) {
        for (auto& n : notes)
            if (n.event.filter == proc && n.event.ident == pid && !n.deleting) n.exited(status);
    }

    void closeDescriptor(uint64_t fd) {
        for (auto it = notes.begin(); it != notes.end();) {
            auto& n = *it;
            if (n.network() && n.event.ident == fd) {
                if (!(n.event.flags & vanished)) {
                    it = notes.erase(it);
                    continue;
                }
                n.gone = true;
            }
            if (n.watch && n.event.ident == fd) {
                if (!(n.event.flags & vanished)) {
                    it = notes.erase(it);
                    continue;
                }
                n.watch->gone = true;
            }
            ++it;
        }
    }

    Time nextTimer() const {
        auto next = Time::max();
        if (opened) for (auto& n : notes)
            if (n.enabled && (n.event.filter == -7 || n.event.filter == proc || n.network() ||
                (n.watch && !n.watch->gone && !n.watch->deleted)) &&
                n.deadline < next && available(n))
                next = n.deadline;
        return next;
    }
    static bool shouldReceive(const Event& e) {
        return e.filter == -8 && !(e.flags & (remove | vanished | eventError));
    }
    bool takeReturn() { return std::exchange(returning, false); }
    template<class P>
    bool pending(P& p) { return opened && (stackReply || !requests.empty() || readyClass(p).priority); }

    template<class P>
    std::optional<Request> take(size_t worker, P& p) {
        if (stackReply) {
            if (worker != stackReply->worker) return {};
            auto request = std::move(stackReply->request);
            stackReply.reset();
            return request;
        }
        if (!opened || !worker || running.contains(worker)) return {};
        auto [c, loop] = readyClass(p);
        if (!requests.empty() && requests.begin()->first > c) {
            auto pp = requests.begin()->second;
            requests.erase(requests.begin());
            running.emplace(worker, Worker{pp, 0, 0});
            return Request{pp, false, {}};
        }
        if (!c) return {};
        Request r{c == manager ? managerPriority : c | 0xffu, !loop && c == manager, {}, loop};
        r.events = collect(p, loop, c, 16);
        running.emplace(worker, Worker{r.priority, c, loop});
        return r;
    }

private:
    template<class P>
    std::vector<Event> collect(P& p, uint64_t loop, uint32_t c, size_t capacity) {
        std::vector<Event> events;
        std::list<Note> serviced;
        for (auto it = notes.begin(); it != notes.end() && events.size() < capacity;) {
            auto current = it++;
            auto& n = *current;
            if (n.loop != loop || !active(n, p) || (!loop && eventClass(n.event.qos) != c)) continue;
            auto& e = events.emplace_back(n.event);
            if (e.filter == proc) {
                e.fflags = n.pending;
                n.pending = 0;
            }
            if (n.network()) {
                e.data = n.bytes;
                e.flags &= ~add;
                e.fflags = e.filter == -13 ? n.pending & e.fflags : 0;
                if (n.eof && e.filter != -13)
                    if (auto socket = p.files.socket(e.ident)) e.fflags = socket->error;
                if (n.eof) e.flags |= 0x8000;
                n.observed = n.pending;
                n.pending = 0;
            }
            if (e.filter == -17) {
                n.active = false;
                continue;
            }
            if (e.filter == -7 && !n.deleting) {
                e.fflags = 0;
                e.ext[0] = 0;
                e.data = 1;
                if (n.interval.count()) {
                    // Advance from the last deadline to avoid cumulative drift.
                    auto now = Clock::now();
                    auto late = now - n.deadline;
                    e.data += late / n.interval;
                    auto delay = n.interval - late % n.interval;
                    n.deadline = delay > Time::max() - now ? Time::max() : now + delay;
                } else n.deadline = Time::max();
            }
            // EV_VANISHED on registration requests a future notification.
            // It must never be echoed with an ordinary message.
            if (!n.deleting && (e.flags & vanished) &&
                ((e.filter == -8 && !p.ports.receivable(e.ident)) || (n.watch && n.watch->gone) || n.gone)) {
                e = {e.ident, e.filter, dispatch2 | vanished | oneshot, e.qos, e.udata, 0, 0, 0, {}};
                n.enabled = false;
                n.deleting = true;
                continue;
            }
            e.flags &= ~vanished;
            if (n.watch) {
                e.data = 0;
                e.fflags = n.deleting ? 0 : n.watch->pending;
                if (e.flags & clear) n.watch->pending = 0;
            }
            if (n.deleting) e.flags = dispatch2 | remove | oneshot;
            if (n.deleting || ((e.flags & oneshot) && (e.flags & dispatch2) != dispatch2)) {
                notes.erase(current);
                continue;
            }
            if (e.flags & clear) n.active = false;
            if (e.flags & dispatch) n.enabled = false;
            if (e.flags & oneshot) n.deleting = true;
            serviced.splice(serviced.end(), notes, current);
        }
        notes.splice(notes.end(), serviced);
        return events;
    }

public:
    template<class P>
    Result syscall(P& p, int number, const Args& a, size_t worker = 0) {
        using namespace idroid::darwin;
        using namespace idroid::gen;
        if (number == B_kqueue_workloop_ctl) return controlLoop(p, a);
        if (number == B_workq_open) {
            opened = true;
            return {0};
        }
        if (number == B_kevent_id && p.ports.trace && a[2]) {
            Event e{};
            if (p.copyIn(a[1], &e, sizeof e)) std::fprintf(stderr,
                " wl(id=%llx filter=%d flags=%x fflags=%x qos=%x udata=%llx data=%llx ext=%llx,%llx,%llx,%llx)",
                (unsigned long long)e.ident, int(e.filter), e.flags, e.fflags, e.qos, (unsigned long long)e.udata,
                (unsigned long long)e.data, (unsigned long long)e.ext[0], (unsigned long long)e.ext[1],
                (unsigned long long)e.ext[2], (unsigned long long)e.ext[3]);
        }
        if (number == B_kevent_qos || number == B_kevent_id) {
            constexpr uint32_t errorsOnly = 2, workq = 0x20, workloop = 0x400;
            auto flags = uint32_t(a[7]);
            uint64_t loop = 0;
            if (number == B_kevent_id) {
                if (!(flags & workloop) || (flags & workq) || !a[0] || a[0] == UINT64_MAX)
                    return {EINVAL_, true};
                loop = a[0];
                bool exists = loopExists(loop);
                if ((flags & 0x20000) && !exists) return {ENOENT_, true};
                if ((flags & 0x40000) && exists) return {EEXIST_, true};
            } else if (!(flags & workq) || (flags & workloop)) return {EBADF_, true};
            bool poll = uint32_t(a[4]) && !(flags & errorsOnly);
            if (poll && (!loop || !(flags & 1))) return {EINVAL_, true};
            auto result = changes(p, a[1], uint32_t(a[2]), a[3], uint32_t(a[4]), loop, flags & errorsOnly);
            if (result.error || result.value || !poll) return result;
            for (auto& [id, w] : running)
                if (id != worker && w.loop == loop) return {0};
            uint64_t left = 0;
            if (a[6] && (!p.accessible(a[6], sizeof left, 3) || !p.copyIn(a[6], &left, sizeof left)))
                return {EFAULT_, true};
            auto capacity = std::min(uint32_t(a[4]), 16u);
            if (left > UINT64_MAX - a[5] || !p.accessible(a[3], capacity * sizeof(Event), 2))
                return {EFAULT_, true};
            uint64_t low = a[5], high = low + left;
            auto events = collect(p, loop, 0, capacity);
            for (auto& e : events)
                if (shouldReceive(e)) p.ports.deliver(p, e, high, low, flags & 8);
            left = high - low;
            if (a[6]) p.copyOut(a[6], &left, sizeof left);
            if (!events.empty()) p.copyOut(a[3], events.data(), events.size() * sizeof(Event));
            return {events.size()};
        }
        if (number != B_workq_kernreturn) return {ENOSYS_, true};
        auto op = uint32_t(a[0]), arg = uint32_t(a[2]), pp = uint32_t(a[3]);
        switch (op) {
        case 0x010: // WQOPS_QUEUE_NEWSPISUPP
            config.serialOffset = arg;
            return {0};
        case 0x400: { // WQOPS_SETUP_DISPATCH
            Config c{};
            if (arg < 8) return {ENOTSUP_, true};
            if (!p.copyIn(a[1], &c, std::min<size_t>(arg, sizeof c))) return {EFAULT_, true};
            if (!c.version || c.flags) return {ENOTSUP_, true};
            if (c.version < 2) c.labelOffset = 0;
            config = c;
            return {0};
        }
        }
        if (!opened) return {EINVAL_, true};
        auto it = running.find(worker);
        switch (op) {
        case 0x020: // WQOPS_QUEUE_REQTHREADS
        case 0x030: // WQOPS_QUEUE_REQTHREADS2
            if (!arg || arg > UINT16_MAX || !qos(pp)) return {EINVAL_, true};
            if (op == 0x030 && arg > 1) return {ENOTSUP_, true};
            if (op == 0x030 && (pp & overcommit)) return {EINVAL_, true};
            if (arg + requests.size() > UINT16_MAX) return {EAGAIN_, true};
            pp = op == 0x030 ? pp | cooperative : pp & ~cooperative;
            for (uint32_t i = 0; i < arg; ++i) requests.emplace(qos(pp), pp);
            return {0};
        case 0x004: // WQOPS_THREAD_RETURN
        case 0x040: // WQOPS_THREAD_KEVENT_RETURN
        case 0x100: // WQOPS_THREAD_WORKLOOP_RETURN
            if (it == running.end() || op != (it->second.loop ? 0x100u : it->second.eventClass ? 0x40u : 4u))
                return {EINVAL_, true};
            if (op != 4 && arg) {
                // XNU kevent_workq_internal and libpthread's
                // workq_handle_stack_events supply an output array even on
                // return. Per-change errors and EV_RECEIPT go there. Only
                // syscall failures such as bad copyin return to the caller.
                const auto& binding = it->second;
                Request reply{binding.priority, !binding.loop && binding.eventClass == manager, {}, binding.loop};
                auto result = changes(p, a[1], arg, 0, 16, binding.loop, false, &reply.events);
                if (result.error) return result;
                if (!reply.events.empty()) {
                    stackReply.emplace(StackReply{worker, std::move(reply)});
                    returning = true;
                    return {0}; // keep this bucket bound across the upcall
                }
            }
            running.erase(it);
            returning = true;
            return {0};
        case 0x080: { // WQOPS_SET_EVENT_MANAGER_PRIORITY
            if (arg & schedPriority) arg &= schedPriority | 0xffffu;
            else {
                auto relative = int8_t(arg) + 1;
                if (!qos(arg) || relative > 0 || relative < -15) return {EINVAL_, true};
                arg &= 0x00ffffffu;
            }
            managerPriority = std::max(managerPriority, arg);
            return {0};
        }
        case 0x200: // WQOPS_SHOULD_NARROW
            if (it == running.end() || (it->second.priority & overcommit) || !qos(arg))
                return {EINVAL_, true};
            for (auto& [id, w] : running)
                if (id != worker && !(w.priority & overcommit) && qos(w.priority) >= qos(arg)) return {1};
            return {0};
        default: return {ENOTSUP_, true};
        }
    }
};
} // namespace iuwp
