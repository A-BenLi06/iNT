// SPDX-License-Identifier: GPL-3.0-or-later
// Workqueue upcalls and EVFILT_USER adapted from iDroid kernel/threads.cpp
// and kernel/kevent.cpp for a cooperatively scheduled Darwin process.
#pragma once
#include "ports.hpp"
#include "files.hpp"
#include <list>
#include <optional>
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
    struct Config {
        uint32_t version, flags;
        uint64_t serialOffset, labelOffset;
    } config{};
    struct Note {
        Event event;
        bool enabled, active, deleting;
        uint64_t loop;
    };
    struct Worker { uint32_t priority, eventClass; uint64_t loop; };
    std::map<size_t, Worker> running;
    std::list<Note> notes;
    std::multimap<uint32_t, uint32_t, std::greater<>> requests;
    bool opened = false, returning = false;
    uint32_t managerPriority = 0;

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

    template<class P>
    static uint32_t inspectQueue(P& p, const Event& e, bool& owned) {
        if (!e.ext[1]) return 0;
        uint64_t value;
        if (!p.copyIn(e.ext[1], &value, sizeof value)) return idroid::darwin::EFAULT_;
        if ((value ^ e.ext[3]) & e.ext[2]) return 70; // ESTALE
        owned = (uint32_t(value) & ~3u) != 0;
        return 0;
    }

    template<class P>
    uint32_t change(P& p, uint64_t loop, Event e) {
        using namespace idroid::darwin;
        if (e.filter != -10 && e.filter != -8 && e.filter != -17) return ENOTSUP_;
        auto it = std::find_if(notes.begin(), notes.end(), [&](const Note& n) {
            return n.loop == loop && n.event.filter == e.filter && n.event.ident == e.ident
                && !((n.event.flags ^ e.flags) & specific)
                && (!(e.flags & specific) || n.event.udata == e.udata);
        });
        if (e.filter == -17) { // EVFILT_WORKLOOP
            if (!loop || e.ident != loop) return EINVAL_;
            if ((e.fflags & 0x8000000f) != 1) return ENOTSUP_; // NOTE_WL_THREAD_REQUEST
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
        bool activate = e.filter == -10 && (e.fflags & trigger);
        if (it == notes.end()) {
            if (!(e.flags & add)) return ENOENT_;
            if (notes.size() >= 4096) return ENOMEM_;
            if ((e.flags & vanished) && (e.flags & dispatch2) != dispatch2) return EINVAL_;
            if (e.filter == -8 && !p.ports.canReceive(e.ident)) return ENOENT_;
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
        if (n.deleting) return 0;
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
    Result changes(P& p, uint64_t input, uint32_t count, uint64_t output, uint32_t capacity, uint64_t loop) {
        using namespace idroid::darwin;
        if (count > 4096 || capacity > INT32_MAX) return {EINVAL_, true};
        std::vector<Event> list(count);
        if (count && !p.copyIn(input, list.data(), count * sizeof(Event))) return {EFAULT_, true};
        uint32_t written = 0;
        for (auto& e : list) {
            auto error = change(p, loop, e);
            if (p.ports.trace) std::fprintf(stderr,
                " change(id=%llx filter=%d flags=%x fflags=%x qos=%x err=%u)",
                (unsigned long long)e.ident, int(e.filter), e.flags, e.fflags, e.qos, error);
            if (written < capacity && (error || (e.flags & receipt))) {
                e.flags |= eventError;
                e.data = error;
                if (!p.copyOut(output, &e, sizeof e)) return {EFAULT_, true};
                output += sizeof e;
                ++written;
            } else if (error) return {error, true};
        }
        return {written};
    }

    // Only one worker can service a given workqueue event bucket at a time.
    // Ordinary requests remain runnable while the callback processes its list.
    template<class P>
    static bool active(const Note& n, P& p) {
        if (n.event.filter == -17 && n.active) {
            bool owned = false;
            return !inspectQueue(p, n.event, owned) && !owned;
        }
        return n.enabled && (n.active || n.deleting ||
               (n.event.filter == -8 && (p.ports.messageSize(n.event.ident) ||
               ((n.event.flags & vanished) && !p.ports.canReceive(n.event.ident)))));
    }
    struct Bucket { uint32_t priority; uint64_t loop; };
    template<class P>
    Bucket readyClass(P& p) const {
        Bucket best{};
        for (auto& n : notes) {
            if (!active(n, p)) continue;
            auto c = eventClass(n.event.qos);
            if (c > best.priority && std::none_of(running.begin(), running.end(),
                [&](auto& w) { return w.second.loop == n.loop &&
                    (n.loop || w.second.eventClass == c); })) best = {c, n.loop};
        }
        return best;
    }

public:
    static bool shouldReceive(const Event& e) {
        return e.filter == -8 && !(e.flags & (remove | vanished));
    }
    bool takeReturn() { return std::exchange(returning, false); }
    template<class P>
    bool pending(P& p) const { return opened && (!requests.empty() || readyClass(p).priority); }

    template<class P>
    std::optional<Request> take(size_t worker, P& p) {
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
            if (e.filter == -17) {
                n.active = false;
                continue;
            }
            // EV_VANISHED on registration requests a future notification.
            // It must never be echoed with an ordinary message.
            if (!n.deleting && e.filter == -8 && (e.flags & vanished) && !p.ports.canReceive(e.ident)) {
                e = {e.ident, e.filter, dispatch2 | vanished | oneshot, e.qos, e.udata, 0, 0, 0, {}};
                n.enabled = false;
                n.deleting = true;
                continue;
            }
            e.flags &= ~vanished;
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
                bool exists = std::any_of(notes.begin(), notes.end(), [&](auto& n) { return n.loop == loop; }) ||
                    std::any_of(running.begin(), running.end(), [&](auto& w) { return w.second.loop == loop; });
                if ((flags & 0x20000) && !exists) return {ENOENT_, true};
                if ((flags & 0x40000) && exists) return {EEXIST_, true};
            } else if (!(flags & workq) || (flags & workloop)) return {EBADF_, true};
            bool poll = uint32_t(a[4]) && !(flags & errorsOnly);
            if (poll && (!loop || !(flags & 1))) return {EINVAL_, true};
            auto result = changes(p, a[1], uint32_t(a[2]), a[3], uint32_t(a[4]), loop);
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
                auto result = changes(p, a[1], arg, 0, 0, it->second.loop);
                if (result.error) return result;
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
