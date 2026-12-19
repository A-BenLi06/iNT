// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e libsystem_kernel/src/{kevent,dnssd}.c.
#pragma once
#include "files.hpp"
#include "vnode.hpp"
#include <cstddef>
#include <list>

namespace iuwp {
// Classic kqueue descriptors have their own watches, independent of the
// workqueue's kevent_qos registrations. Duplicated descriptors share a queue.
class LegacyQueue {
    // The first 32 bytes are Darwin LP64 kevent. kevent64 adds ext[2].
    struct Event {
        uint64_t ident;
        int16_t filter;
        uint16_t flags;
        uint32_t fflags;
        int64_t data;
        uint64_t udata, ext[2];
    };
    static_assert(offsetof(Event, ext) == 32 && sizeof(Event) == 48);
    static constexpr int16_t readFilter = -1, writeFilter = -2, vnode = -4, user = -10;
    enum : uint16_t {
        add = 1, remove = 2, enable = 4, disable = 8, oneshot = 16,
        clear = 32, dispatch = 128, eof = 0x8000
    };
    struct Note {
        Event event;
        uint64_t generation;
        uint32_t observed = 0;
        bool enabled = true, triggered = false;
        std::shared_ptr<VnodeWatch> watch{};
    };
    std::list<Note> notes;

    // A close removes the watch even if a dup keeps the underlying object alive.
    template<class P>
    void prune(P& p) {
        notes.remove_if([&](const Note& n) {
            return n.event.filter != user && n.generation != p.files.generation(n.event.ident);
        });
    }

public:
    template<class P>
    Result submit(P& p, uint64_t address, int count, bool wide) {
        using namespace idroid::darwin;
        if (count < 0 || count > 4096) return {EINVAL_, true};
        auto stride = wide ? sizeof(Event) : offsetof(Event, ext);
        if (count && !p.accessible(address, count * stride, 1)) return {EFAULT_, true};
        prune(p);
        for (int i = 0; i < count; ++i, address += stride) {
            Event e{};
            if (!p.copyIn(address, &e, stride)) return {EFAULT_, true};
            if (e.filter != readFilter && e.filter != writeFilter && e.filter != vnode && e.filter != user)
                return {EINVAL_, true};
            if (e.flags & ~(add | remove | enable | disable | oneshot | clear | dispatch))
                return {ENOTSUP_, true};
            auto it = std::find_if(notes.begin(), notes.end(), [&](const Note& n) {
                return n.event.filter == e.filter && n.event.ident == e.ident;
            });
            bool fresh = it == notes.end();
            if (!(e.flags & add)) {
                if (fresh) return {ENOENT_, true};
                if (e.flags & remove) {
                    notes.erase(it);
                    continue;
                }
            } else {
                if (e.filter != user && !p.files.contains(e.ident)) return {EBADF_, true};
                if (fresh && notes.size() >= 256) return {ENOMEM_, true};
                std::shared_ptr<VnodeWatch> watch;
                if (e.filter == vnode) {
                    if (auto error = p.vnodes.attach(p.files, e.ident, e.fflags, watch)) return {error, true};
                    if (!fresh) {
                        it->watch->sample(p.files.vnodeHandle(e.ident), it->event.fflags, false);
                        watch->pending |= it->watch->pending & e.fflags;
                    }
                } else if (e.filter != user && !p.files.socket(e.ident)) {
                    return {ENOTSUP_, true};
                }
                if (fresh) {
                    it = notes.insert(it, Note{e, p.files.generation(e.ident)});
                }
                it->watch = std::move(watch);
                if (fresh || e.filter != user) {
                    it->event = e;
                    it->event.flags &= oneshot | clear | dispatch;
                    it->observed = 0;
                } else it->event.udata = e.udata;
            }
            if (e.flags & disable) it->enabled = false;
            if (e.flags & enable) {
                it->enabled = true;
                it->observed = 0;
            }
            if (e.filter == user) {
                // NOTE_FFAND, NOTE_FFOR and NOTE_FFCOPY modify stored flags.
                // Multiple NOTE_TRIGGER requests coalesce until delivery.
                auto bits = e.fflags & 0x00ffffffu;
                auto& stored = it->event.fflags;
                if (fresh) stored = bits;
                else switch (e.fflags >> 30) {
                case 1: stored &= bits; break;
                case 2: stored |= bits; break;
                case 3: stored = bits; break;
                }
                if (e.fflags & 0x01000000u) it->triggered = true;
                it->event.data = e.data;
            }
        }
        return {0};
    }

    template<class P>
    Result collect(P& p, uint64_t address, int count, bool wide, bool peek = false) {
        using namespace idroid::darwin;
        if (count < 0) return {EINVAL_, true};
        auto stride = wide ? sizeof(Event) : offsetof(Event, ext);
        prune(p);
        int written = 0;
        auto it = notes.begin();
        // Rotate delivered watches so a readable stream cannot starve a
        // pending user event when libinfo requests one result at a time.
        for (size_t left = notes.size(); left && written < count; --left) {
            auto current = it++;
            auto& n = *current;
            if (!n.enabled) continue;
            auto event = n.event;
            uint32_t state = 0;
            if (event.filter == user) {
                if (!n.triggered) continue;
            } else if (n.watch) {
                n.watch->sample(p.files.vnodeHandle(event.ident), event.fflags, false);
                if (!n.watch->pending) continue;
                event.fflags = n.watch->pending;
                event.data = 0;
            } else {
                auto socket = p.files.socket(event.ident);
                if (!socket) continue;
                bool closed = false;
                state = socket->events(event.filter, event.fflags, n.event.data, event.data, closed);
                n.observed &= state;
                if (!state || ((event.flags & clear) && !(state & ~n.observed))) continue;
                if (closed) event.flags |= eof;
                event.fflags = closed ? socket->error : 0;
            }
            if (peek) return {1}; // poll/select must not consume or disable a watch
            if (!p.copyOut(address, &event, stride)) return {EFAULT_, true};
            ++written;
            address += stride;
            if (event.flags & oneshot) notes.erase(current);
            else {
                if (event.flags & dispatch) n.enabled = false;
                if (event.flags & clear) {
                    n.triggered = false;
                    n.observed = state;
                    if (n.watch) n.watch->pending = 0;
                }
                notes.splice(notes.end(), notes, current);
            }
        }
        return {uint64_t(written)};
    }
    template<class P>
    bool readable(P& p) { return collect(p, 0, 1, false, true).value != 0; }
};
} // namespace iuwp
