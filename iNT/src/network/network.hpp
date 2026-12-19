#pragma once
#include "../vfs/files.hpp"
#include "necp.hpp"
#include "../vfs/legacy_queue.hpp"
#include "kernel/gen/trap_names.inc"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <array>
#include <chrono>
#include <deque>
#include <optional>
#include <utility>

namespace iuwp {
// Windows port of the Internet client subset of iDroid's
// kernel/bsd_net.cpp. Only GuestSocket owns a Winsock handle. Darwin fds and
// LP64 user structures never alias host descriptors or guest pointers.
class GuestSocket {
    static constexpr size_t streamCapacity = 65536;
    static constexpr size_t atomicPipeWrite = 512; // XNU PIPE_BUF
    std::weak_ptr<GuestSocket> peer;
    std::deque<std::vector<char>> packets;
    std::deque<char> stream;
    size_t queued = 0;
    bool full() const { return packets.size() >= 128 || queued >= 65536 || stream.size() >= streamCapacity; }
public:
    bool localStream = false;
    PipeEnd pipeEnd = PipeEnd::none;
    std::unique_ptr<DnsSd> dns;
    SOCKET handle = INVALID_SOCKET;
    uint32_t family;
    uint32_t error = 0, connectError = 0;
    bool udp = false;
    bool connecting = false, connected = false, noSigpipe = false;
    bool readClosed = false, writeClosed = false;
    bool noFallback = false;
    Necp::Uuid client{};
    explicit GuestSocket(uint32_t family) : family(family) {}
    GuestSocket(const GuestSocket&) = delete;
    ~GuestSocket() { if (handle != INVALID_SOCKET) closesocket(handle); }

    // CFSocket uses an AF_UNIX datagram pair to interrupt select(). Keep
    // the wakeup traffic inside one virtual process, without a host port.
    static Result pair(Files& files, bool stream, std::optional<uint32_t> pipeFlags = {}) {
        auto a = std::make_shared<GuestSocket>(1);
        auto b = std::make_shared<GuestSocket>(1);
        a->peer = b;
        b->peer = a;
        a->localStream = b->localStream = stream;
        a->connected = b->connected = true;
        if (pipeFlags) {
            a->pipeEnd = PipeEnd::read;
            b->pipeEnd = PipeEnd::write;
        }
        auto first = files.addSocket(a, {}, {}, a->pipeEnd, pipeFlags.value_or(0));
        if (first.error) return first;
        auto second = files.addSocket(b, {}, {}, b->pipeEnd, pipeFlags.value_or(0));
        if (second.error) {
            files.close(first.value);
            return second;
        }
        return {first.value, false, uint32_t(second.value)};
    }

    std::shared_ptr<GuestSocket> statusReceiver() const {
        return localStream && !dns ? peer.lock() : nullptr;
    }
    Result packet(std::vector<char>& bytes, bool writing, bool peek, bool& truncated, GuestSocket* status) {
        using namespace idroid::darwin;
        if (localStream) {
            if (!connected) return {57, true}; // ENOTCONN
            if (bytes.empty()) return {0};
            if (writing) {
                if (dns) return dns->send(bytes, stream, status ? &status->stream : nullptr);
                auto target = peer.lock();
                if (!target) return {EPIPE_, true};
                auto available = streamCapacity - target->stream.size();
                if (!available || (pipeEnd == PipeEnd::write && bytes.size() <= atomicPipeWrite &&
                                   bytes.size() > available)) return {EAGAIN_, true};
                auto count = std::min(bytes.size(), available);
                target->stream.insert(target->stream.end(), bytes.begin(), bytes.begin() + count);
                return {count};
            }
            if (dns) dns->poll(stream);
            if (stream.empty()) return !dns && peer.expired() ? Result{0} : Result{EAGAIN_, true};
            auto count = std::min(bytes.size(), stream.size());
            std::copy_n(stream.begin(), count, bytes.begin());
            if (!peek) stream.erase(stream.begin(), stream.begin() + count);
            return {count};
        }
        if (writing) {
            auto target = peer.lock();
            if (!target) return {EPIPE_, true};
            if (target->full()) return {EAGAIN_, true};
            target->queued += bytes.size();
            target->packets.push_back(bytes);
            return {bytes.size()};
        }
        if (packets.empty()) return peer.expired() ? Result{0} : Result{EAGAIN_, true};
        auto& message = packets.front();
        auto size = std::min(bytes.size(), message.size());
        truncated = size < message.size();
        std::copy_n(message.begin(), size, bytes.begin());
        if (!peek) {
            queued -= message.size();
            packets.pop_front();
        }
        return {size};
    }

    static uint32_t translate(int e = WSAGetLastError()) {
        using namespace idroid::darwin;
        // Winsock retained the BSD errno numbering in this range.
        if (e >= WSAEWOULDBLOCK && e <= WSAENOTEMPTY) return e - WSABASEERR;
        if (e == WSAEACCES) return EACCES_;
        if (e == WSAEINVAL) return EINVAL_;
        if (e == WSAEFAULT) return EFAULT_;
        if (e == WSAEMFILE) return EMFILE_;
        if (e == WSAEINTR) return EINTR_;
        return e ? EIO_ : 0;
    }
    Result open() {
        if (int e = startWinsock()) return {translate(e), true};
        handle = WSASocketW(family == 2 ? AF_INET : AF_INET6,
                            udp ? SOCK_DGRAM : SOCK_STREAM, udp ? IPPROTO_UDP : IPPROTO_TCP,
                            nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
        u_long on = 1;
        if (handle == INVALID_SOCKET || ioctlsocket(handle, FIONBIO, &on))
            return {translate(), true};
        return {0};
    }

    // On Winsock a failed nonblocking connect signals exceptfds. Save the
    // pending error across poll calls until the guest consumes SO_ERROR.
    void finishConnect() {
        if (!connecting) return;
        fd_set writable{1, {handle}}, failed{1, {handle}};
        timeval now{};
        int n = ::select(0, nullptr, &writable, &failed, &now);
        if (!n) return;
        connecting = false;
        if (n == SOCKET_ERROR) error = translate();
        else if (failed.fd_count) {
            int e = 0, size = sizeof e;
            if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &size))
                error = translate();
            else error = e ? translate(e) : idroid::darwin::ECONNREFUSED_;
        } else connected = true;
        connectError = error;
    }
    void checkError() {
        finishConnect();
        if (!connected || error) return;
        int e = 0, size = sizeof e;
        if (::getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &size))
            error = translate();
        else if (e) error = translate(e);
    }

    // Darwin socket event filters (XNU event_private.h). Use Winsock to
    // sample the guest stream without draining data or consuming SO_ERROR.
    uint32_t events(int16_t filter, uint32_t flags, int64_t low, int64_t& data, bool& eof) {
        short mask = ready(filter == -2 ? 4 : 1);
        eof = false;
        data = 0;
        if (filter == -13) {
            uint32_t bits = 0;
            if (error || connectError) {
                bits = 0x1006;
                data = error ? error : connectError;
                if (data == 54 || data == 61) bits |= 1;
                if (data == 60) bits |= 8;
                eof = true;
            } else if (connected) {
                bits = 0x800;
                if (readClosed) bits |= 2;
                if (writeClosed) bits |= 4;
                if (readClosed && writeClosed) bits = 0x1006;
                data = (bits & 0x1000) ? 2 : 1;
            }
            return (bits & flags) | (eof ? 0x80000000u : 0);
        }
        // A peer FIN closes the read half only. EOF also counts as a new
        // transition when the preceding READ already reported buffered data.
        eof = (mask & 8) || ((family == 1 || filter == -1) ? (mask & 16) != 0 : writeClosed);
        if (filter == -1 && (mask & 1)) {
            u_long count = 0;
            if (localStream) data = int64_t(stream.size());
            else if (family == 1) data = packets.empty() ? 0 : int64_t(packets.front().size());
            else if (!ioctlsocket(handle, FIONREAD, &count)) data = count;
            if (!eof && (flags & 1) && data < low) return 0;
        } else if (filter == -2 && (mask & 4)) data = 1;
        return (eof ? 2u : 0u) | (mask & (filter == -2 ? 4 : 1) ? 1u : 0u);
    }

    short ready(short events) {
        constexpr short input = 1 | 0x40, output = 4, failed = 8, hangup = 16;
        if (family == 1) {
            auto target = peer.lock();
            if (dns) dns->poll(stream);
            short result = packets.empty() && stream.empty() ? 0 : events & input;
            if (dns) return result | (events & output);
            if (localStream && !connected) return 0;
            if (pipeEnd == PipeEnd::read) return target ? result : result | hangup;
            if (pipeEnd == PipeEnd::write) {
                if (!target) return failed;
                return streamCapacity - target->stream.size() >= atomicPipeWrite ? events & output : 0;
            }
            if (!target) return result | hangup;
            if (!target->full()) result |= events & output;
            return result;
        }
        finishConnect();
        if (connecting) return 0;
        if (error) return failed | hangup;
        if (!connected) return 0;
        WSAPOLLFD watch{handle, short(POLLRDNORM | ((events & output) ? POLLWRNORM : 0) |
                                    ((events & 2) ? POLLRDBAND : 0)), 0};
        if (WSAPoll(&watch, 1, 0) == SOCKET_ERROR) return failed;
        short result = 0;
        if (watch.revents & (POLLERR | POLLNVAL)) {
            checkError();
            result |= failed;
        }
        if (watch.revents & POLLHUP) result |= hangup;
        if (watch.revents & POLLRDBAND) result |= events & 2;
        // A datagram can be empty, and a one-byte peek can fail with
        // WSAEMSGSIZE. Neither is a stream EOF or a transport error.
        if (udp && (watch.revents & POLLRDNORM)) result |= events & input;
        else if (watch.revents & POLLRDNORM) {
            char byte;
            int n = ::recv(handle, &byte, 1, MSG_PEEK);
            if (!n) readClosed = true;
            if (n == SOCKET_ERROR) {
                int e = WSAGetLastError();
                if (e != WSAEWOULDBLOCK) {
                    if (!error) error = translate(e);
                    result |= failed;
                }
            } else result |= events & input;
        }
        if (readClosed) result |= hangup | (events & input);
        if (!writeClosed && !(result & failed) && (watch.revents & POLLWRNORM)) result |= events & output;
        return result;
    }
};

class Network {
    using Clock = std::chrono::steady_clock;
    using Attempt = std::function<std::optional<Result>()>;
    struct Waiting {
        Attempt attempt;
        Clock::time_point deadline;
    };
    std::map<size_t, Waiting> waits;

    Result defer(size_t thread, Attempt attempt, Clock::time_point deadline = Clock::time_point::max()) {
        if (auto result = attempt()) return *result;
#ifdef IUWP_NATIVE_BACKEND
        // The native exception handler returns directly to the guest.
        // It has no scheduler to resume a deferred syscall.
        (void)thread;
        (void)deadline;
        return {idroid::darwin::ENOTSUP_, true};
#else
        waits.emplace(thread, Waiting{std::move(attempt), deadline});
        blocking = true;
        return {0};
#endif
    }

    template<class P>
    Result connect(P& p, uint64_t fd, const std::shared_ptr<GuestSocket>& s, uint64_t address, uint32_t size) {
        using namespace idroid::darwin;
        static_assert(sizeof(sockaddr_in) == 16 && sizeof(sockaddr_in6) == 28);
        sockaddr_storage storage{};
        auto* bytes = reinterpret_cast<uint8_t*>(&storage);
        int len = s->family == 2 ? 16 : 28;
        if (size < uint32_t(len)) return {EINVAL_, true};
        if (!p.copyIn(address, bytes, len)) return {EFAULT_, true};
        if (bytes[1] != s->family) return {EAFNOSUPPORT_, true};
        storage.ss_family = s->family == 2 ? AF_INET : AF_INET6;
        if (mode == NetworkMode::loopback && !Necp::loopback(s->family, bytes)) return {EACCES_, true};
        // Winsock treats a wildcard UDP address as a disconnect.
        if (s->udp && (!(bytes[2] | bytes[3]) ||
            std::all_of(bytes + (len == 16 ? 4 : 8), bytes + (len == 16 ? 8 : 24),
                        [](uint8_t b) { return b == 0; }))) return {EINVAL_, true};
        s->finishConnect();
        if (s->connecting) return {EALREADY_, true};
        if (s->connected) return {56, true}; // EISCONN
        s->error = s->connectError = 0;
        if (!::connect(s->handle, reinterpret_cast<sockaddr*>(&storage), len)) {
            s->connected = true;
            return {0};
        }
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK && e != WSAEINPROGRESS) return {GuestSocket::translate(e), true};
        s->connecting = true;
        if (p.files.nonblocking(fd)) return {EINPROGRESS_, true};
        return defer(p.current, [&p, fd, generation = p.files.generation(fd)]() -> std::optional<Result> {
            auto socket = p.files.socket(fd);
            if (!socket || p.files.generation(fd) != generation) return Result{EBADF_, true};
            socket->finishConnect();
            if (socket->connecting) return {};
            socket->error = 0;
            return Result{socket->connectError, socket->connectError != 0};
        });
    }

    template<class P>
    static Result copyValue(P& p, uint64_t address, uint64_t length, const void* data, uint32_t size) {
        uint32_t capacity;
        if (!p.copyIn(length, &capacity, sizeof capacity) ||
            (capacity && !p.copyOut(address, data, std::min(size, capacity))) ||
            !p.copyOut(length, &size, sizeof size)) return {idroid::darwin::EFAULT_, true};
        return {0};
    }

    template<class P>
    static Result name(P& p, GuestSocket& s, bool peer, uint64_t address, uint64_t length) {
        if (s.family == 1) {
            uint8_t local[] = {2, 1};
            return copyValue(p, address, length, local, sizeof local);
        }
        sockaddr_storage storage{};
        auto* native = reinterpret_cast<sockaddr*>(&storage);
        int size = sizeof storage;
        if (peer ? ::getpeername(s.handle, native, &size) : ::getsockname(s.handle, native, &size))
            return {GuestSocket::translate(), true};
        auto* bytes = reinterpret_cast<uint8_t*>(&storage);
        bytes[0] = uint8_t(size);
        bytes[1] = uint8_t(s.family);
        return copyValue(p, address, length, bytes, size);
    }

    // Darwin constants follow ioswine libsystem_kernel/src/bsd_sock.c.
    template<class P>
    static Result option(P& p, GuestSocket& s, bool set, uint32_t level, uint32_t key,
                         uint64_t address, uint64_t length) {
        using namespace idroid::darwin;
        if (level == 0xffff && key == 0x1111) { // SO_NECP_CLIENTUUID
            if (s.family == 1) return {EINVAL_, true};
            if (!set) return copyValue(p, address, length, s.client.data(), s.client.size());
            Necp::Uuid id{};
            if (length != id.size()) return {EINVAL_, true};
            if (!p.copyIn(address, id.data(), id.size())) return {EFAULT_, true};
            if (id == Necp::Uuid{}) return {EINVAL_, true};
            for (uint64_t fd = 0; fd < Files::descriptorLimit; ++fd) {
                auto session = p.files.necp(fd);
                if (session && session->owns(id)) {
                    s.client = id;
                    return {0};
                }
            }
            return {ENOENT_, true};
        }
        int value = 0, size = sizeof value;
        if (set) {
            if (uint32_t(length) < sizeof value) return {EINVAL_, true};
            if (!p.copyIn(address, &value, sizeof value)) return {EFAULT_, true};
        }
        if (level == 0xffff && key == 0x20000) { // SO_NOAPNFALLBK
            if (set) s.noFallback = value != 0;
            value = s.noFallback;
        } else if (level == 0xffff && key == 0x1022) {
            if (set) s.noSigpipe = value != 0;
            value = s.noSigpipe;
        } else if (!set && level == 0xffff && key == 0x1008) value = s.udp || (s.family == 1 && !s.localStream) ? 2 : 1;
        else if (!set && level == 0xffff && key == 0x1007) {
            s.checkError();
            value = s.error;
            if (p.ports.trace) std::fprintf(stderr, " SO_ERROR=%d", value);
            auto result = copyValue(p, address, length, &value, sizeof value);
            if (!result.error) s.error = 0;
            return result;
        } else {
            if (s.family == 1) return {ENOPROTOOPT_, true};
            int native = 0;
            if (!s.udp && level == 6 && key == 1) native = TCP_NODELAY;
            if (level == 0xffff) {
                if (key == 8) native = SO_KEEPALIVE;
                if (key == 0x1001) native = SO_SNDBUF;
                if (key == 0x1002) native = SO_RCVBUF;
            }
            if (!native) return {ENOPROTOOPT_, true};
            auto* data = reinterpret_cast<char*>(&value);
            if (set ? ::setsockopt(s.handle, level, native, data, size)
                    : ::getsockopt(s.handle, level, native, data, &size))
                return {GuestSocket::translate(), true};
        }
        return set ? Result{0} : copyValue(p, address, length, &value, sizeof value);
    }

    template<class P>
    Result poll(P& p, uint64_t address, uint32_t count, int32_t timeout) {
        using namespace idroid::darwin;
        struct PollFd { int32_t fd; int16_t events, returned; };
        static_assert(sizeof(PollFd) == 8);
        if (count > Files::descriptorLimit) return {EINVAL_, true};
        std::vector<PollFd> entries(count);
        if (count && !p.copyIn(address, entries.data(), count * sizeof(PollFd))) return {EFAULT_, true};
        std::vector<uint64_t> original;
        for (auto& e : entries) original.push_back(p.files.generation(e.fd));
        auto deadline = timeout < 0 ? Clock::time_point::max() : Clock::now() + std::chrono::milliseconds(timeout);
        return defer(p.current, [&p, address, entries = std::move(entries), original = std::move(original),
                                 deadline]() mutable -> std::optional<Result> {
            unsigned ready = 0;
            std::map<GuestSocket*, short> observed;
            for (auto& e : entries) {
                if (auto socket = p.files.stream(e.fd)) observed[socket.get()] |= e.events;
            }
            for (auto& [socket, events] : observed) events = socket->ready(events);
            for (size_t i = 0; i < entries.size(); ++i) {
                auto& e = entries[i];
                e.returned = 0;
                if (e.fd < 0) continue;
                if (!p.files.contains(e.fd) || p.files.generation(e.fd) != original[i])
                    e.returned = 32; // POLLNVAL, including reuse while the guest slept
                else if (auto socket = p.files.stream(e.fd))
                    e.returned = observed.at(socket.get()) & (e.events | 8 | 16);
                else if (auto session = p.files.necp(e.fd))
                    e.returned = session->unread() ? e.events & (1 | 0x40) : 0;
                else if (auto queue = p.files.queue(e.fd))
                    e.returned = queue->readable(p) ? e.events & (1 | 0x40) : 0;
                else e.returned = e.events & (1 | 4 | 0x40); // regular files
                if (e.returned) ++ready;
            }
            if (!ready && Clock::now() < deadline) return {};
            if (!entries.empty() && !p.copyOut(address, entries.data(), entries.size() * sizeof(PollFd)))
                return Result{EFAULT_, true};
            return Result{ready};
        }, deadline);
    }

    // libinfo uses classic kevent to sleep on a shared DNS stream and a
    // user wakeup. Apply the changes only once, then yield to other threads.
    template<class P>
    Result kevent(P& p, std::array<uint64_t, 8> a, bool wide) {
        using namespace idroid::darwin;
        auto queue = p.files.queue(a[0]);
        if (!queue) return {EBADF_, true};
        auto count = int32_t(a[4]);
        if (count < 0 || (wide && (a[5] & ~1ull))) return {EINVAL_, true};
        auto timeout = a[wide ? 6 : 5];
        auto deadline = Clock::time_point::max();
        if (wide && (a[5] & 1)) deadline = Clock::now();
        else if (timeout) {
            struct { int64_t seconds, nanos; } ts;
            if (!p.copyIn(timeout, &ts, sizeof ts)) return {EFAULT_, true};
            if (ts.seconds < 0 || ts.nanos < 0 || ts.nanos >= 1000000000) return {EINVAL_, true};
            deadline = Clock::now() + std::chrono::seconds(std::min<int64_t>(ts.seconds, INT32_MAX))
                                   + std::chrono::nanoseconds(ts.nanos);
        }
        auto result = queue->submit(p, a[1], int32_t(a[2]), wide);
        if (result.error || !count) return result;
        return defer(p.current, [&p, a, wide, count, deadline, generation = p.files.generation(a[0])]()
            -> std::optional<Result> {
            auto q = p.files.queue(a[0]);
            if (!q || p.files.generation(a[0]) != generation) return Result{EBADF_, true};
            auto ready = q->collect(p, a[3], count, wide);
            if (ready.error || ready.value || Clock::now() >= deadline) return ready;
            return {};
        }, deadline);
    }

    // Darwin select uses arrays of 32-bit words, unlike Winsock fd_set.
    // As in iDroid bsd_fs.cpp, count ready bits, not distinct descriptors.
    template<class P>
    Result selectSets(P& p, std::array<uint64_t, 8> a) {
        using namespace idroid::darwin;
        auto n = uint32_t(a[0]);
        if (n > Files::descriptorLimit) return {EINVAL_, true};
        auto deadline = Clock::time_point::max();
        if (a[4]) {
            struct Timeout { int64_t seconds; int32_t micros, padding; } tv;
            if (!p.copyIn(a[4], &tv, sizeof tv)) return {EFAULT_, true};
            if (tv.seconds < 0 || tv.micros < 0 || tv.micros >= 1000000) return {EINVAL_, true};
            deadline = Clock::now() + std::chrono::seconds(std::min<int64_t>(tv.seconds, INT32_MAX)) +
                       std::chrono::microseconds(tv.micros);
        }
        using Sets = std::array<std::array<uint32_t, Files::descriptorLimit / 32>, 3>;
        Sets inputs{};
        auto length = ((n + 31) / 32) * sizeof(uint32_t);
        for (size_t i = 0; i < 3; ++i)
            if (length && a[i+1] && !p.copyIn(a[i+1], inputs[i].data(), length)) return {EFAULT_, true};
        struct Watch { uint32_t fd; short events; uint64_t generation; };
        std::vector<Watch> watches;
        static constexpr short bits[] = {1, 4, 2};
        for (uint32_t fd = 0; fd < n; ++fd) {
            short events = 0;
            for (size_t i = 0; i < 3; ++i)
                if (inputs[i][fd/32] & (1u << (fd%32))) events |= bits[i];
            if (events) watches.push_back({fd, events, p.files.generation(fd)});
        }
        return defer(p.current, [&p, a, length, deadline, watches = std::move(watches)]() -> std::optional<Result> {
            Sets outputs{};
            unsigned ready = 0;
            for (auto& [fd, events, generation] : watches) {
                if (!p.files.contains(fd) || p.files.generation(fd) != generation) return Result{EBADF_, true};
                auto socket = p.files.stream(fd);
                auto session = p.files.necp(fd);
                auto queue = p.files.queue(fd);
                auto observed = socket ? socket->ready(events) : session ? int(session->unread()) :
                                queue ? int(queue->readable(p)) : 5;
                if (observed & (8 | 16)) observed |= 5;
                if (auto end = p.files.pipeEnd(fd); end != PipeEnd::none)
                    observed &= end == PipeEnd::read ? 1 : 4;
                for (size_t i = 0; i < 3; ++i) {
                    if (!(observed & events & bits[i])) continue;
                    outputs[i][fd/32] |= 1u << (fd%32);
                    ++ready;
                }
            }
            if (!ready && Clock::now() < deadline) return {};
            for (size_t i = 0; i < 3; ++i)
                if (length && a[i+1] && !p.copyOut(a[i+1], outputs[i].data(), length)) return Result{EFAULT_, true};
            return Result{ready};
        }, deadline);
    }

    // ioswine darwin_msghdr, Darwin LP64 layout. Ancillary data and
    // destination overrides are deliberately unsupported for TCP streams.
    struct Message {
        uint64_t name;
        uint32_t nameLength;
        uint64_t vectors;
        int32_t count;
        uint64_t control;
        uint32_t controlLength, flags;
    };
    static_assert(sizeof(Message) == 48 && offsetof(Message, flags) == 44);

public:
    NetworkMode mode = NetworkMode::off;
    bool blocking = false;
    struct IoVec { uint64_t base, length; };

    template<class Notify>
    Clock::time_point pollWaits(Notify notify) {
        blocking = false;
        auto next = Clock::time_point::max();
        for (auto it = waits.begin(); it != waits.end();) {
            if (auto result = it->second.attempt()) {
                notify(it->first, *result);
                it = waits.erase(it);
            } else {
                next = std::min({next, it->second.deadline, Clock::now() + std::chrono::milliseconds(4)});
                ++it;
            }
        }
        return next;
    }

    template<class P>
    Result transfer(P& p, uint64_t fd, std::vector<IoVec> vectors, bool writing,
                    uint32_t flags = 0, uint64_t header = 0, const uint64_t* guard = nullptr,
                    std::shared_ptr<GuestSocket> status = {}) {
        using namespace idroid::darwin;
        if (!p.files.allowed(fd, writing)) return {EBADF_, true};
        if (writing) {
            auto valid = p.files.checkGuard(fd, true, guard);
            if (valid.error) return valid;
        }
        constexpr uint32_t peek = 2, dontWait = 0x80;
        if (flags & ~(dontWait | (writing ? 0 : peek))) return {EOPNOTSUPP_, true};
        // One host call can complete a short transfer. Never wait for the
        // next iovec after consuming bytes from the stream.
        uint64_t total = 0;
        for (auto& v : vectors) {
            if (v.length > INT64_MAX - total) return {EINVAL_, true};
            total += v.length;
        }
        auto s = p.files.stream(fd);
        if (!s) return {ENOTSOCK_, true};
        if (s->udp) {
            if (!s->connected) return {57, true}; // ENOTCONN
            if (writing && total > (s->family == 2 ? 65507u : 65527u)) return {40, true};
        } else if (s->family == 1) {
            if (s->pipeEnd == PipeEnd::none && total > 65536 && writing) return {40, true}; // EMSGSIZE
            if (!total && s->pipeEnd != PipeEnd::none) return {0};
        } else if (!total) return {0};
        int count = int(std::min<uint64_t>(total, 65536));
        bool immediate = p.files.nonblocking(fd) || (flags & dontWait);
        return defer(p.current, [&p, fd, generation = p.files.generation(fd), writing, flags, header,
                                 immediate, count, vectors = std::move(vectors), status = std::move(status),
                                 bytes = std::vector<char>{}]() mutable -> std::optional<Result> {
            auto socket = p.files.stream(fd);
            if (!socket || p.files.generation(fd) != generation) return Result{EBADF_, true};
            if (socket->pipeEnd == PipeEnd::none && !(immediate && socket->udp) &&
                (!bytes.empty() || socket->udp) &&
                !socket->ready(writing ? 4 : 1)) return {};
            if (socket->error) return Result{std::exchange(socket->error, 0), true};
            if (writing && socket->writeClosed) return Result{EPIPE_, true};
            if (!writing && socket->readClosed) return Result{0};
            if (header && !p.accessible(header, sizeof(Message), 2)) return Result{EFAULT_, true};
            // A different guest thread can unmap buffers during a wait.
            // Validate the entire scatter list before consuming any bytes.
            // Read the entire datagram so a short scatter list returns
            // Darwin MSG_TRUNC instead of Winsock WSAEMSGSIZE. Keep a
            // valid buffer even for a zero-byte send.
            bytes.resize(socket->udp ? (writing ? std::max(1, count) : 65536) : count);
            int cursor = 0;
            for (auto& v : vectors) {
                int n = int(std::min<uint64_t>(v.length, count - cursor));
                if (n && !p.accessible(v.base, n, writing ? 1 : 2)) return Result{EFAULT_, true};
                if (writing && n) p.memory.read(v.base, bytes.data() + cursor, n);
                cursor += n;
                if (cursor == count) break;
            }
            bool truncated = false;
            int n;
            if (socket->family == 1) {
                auto result = socket->packet(bytes, writing, flags & peek, truncated, status.get());
                if (result.error && result.value == EAGAIN_ && !immediate) return {};
                if (result.error) return result;
                n = int(result.value);
            } else n = writing ? ::send(socket->handle, bytes.data(), count, 0)
                               : ::recv(socket->handle, bytes.data(), int(bytes.size()), flags & peek ? MSG_PEEK : 0);
            if (n == SOCKET_ERROR) {
                int error = WSAGetLastError();
                if (error == WSAEWOULDBLOCK && !immediate) return {};
                return Result{GuestSocket::translate(error), true};
            }
            if (!writing) {
                if (socket->udp && n > count) {
                    n = count;
                    truncated = true;
                }
                cursor = 0;
                for (auto& v : vectors) {
                    int part = int(std::min<uint64_t>(v.length, n - cursor));
                    if (part) p.memory.write(v.base, bytes.data() + cursor, part);
                    cursor += part;
                    if (cursor == n) break;
                }
                if (!n && socket->family != 1 && !socket->udp) socket->readClosed = true;
                if (header) {
                    uint32_t zero = 0;
                    p.memory.write(header + offsetof(Message, nameLength), &zero, sizeof zero);
                    uint64_t result = truncated ? 0x10ull << 32 : 0; // MSG_TRUNC
                    p.memory.write(header + offsetof(Message, controlLength), &result, sizeof result);
                }
            }
            return Result{uint32_t(n)};
        });
    }

    template<class P>
    Result syscall(P& p, int32_t number, const std::array<uint64_t, 8>& a) {
        using namespace idroid::gen;
        using namespace idroid::darwin;
        // Local event queues and descriptor waits need no network access.
        // Keep socket creation, NECP and all network I/O behind the policy.
        if (number == B_kqueue) return p.files.addSocket({}, {}, std::make_shared<LegacyQueue>());
        if (number == B_kevent || number == B_kevent64) return kevent(p, a, number == B_kevent64);
        if (number == B_poll || number == B_poll_nocancel) return poll(p, a[0], a[1], a[2]);
        if (number == B_select || number == B_select_nocancel) return selectSets(p, a);
        if (number == B_pipe || number == B_pipe2) {
            auto flags = number == B_pipe2 ? uint32_t(a[1]) : 0u;
            if (flags & ~(O_NONBLOCK_ | O_CLOEXEC_ | O_CLOFORK_)) return {EINVAL_, true};
            // iDroid's bsd_fs.cpp and XNU pipe return both guest fds in registers.
            return GuestSocket::pair(p.files, true, flags);
        }
        auto fd = a[0];
        if (number == B_ioctl && (p.files.pipeEnd(fd) != PipeEnd::none || mode != NetworkMode::off)) {
            if (!p.files.stream(fd) || uint32_t(a[1]) != 0x8004667e) return {ENOSYS_, true}; // FIONBIO
            int32_t enabled;
            if (!p.copyIn(a[2], &enabled, sizeof enabled)) return {EFAULT_, true};
            std::string path;
            return p.files.control(fd, 4, enabled ? O_NONBLOCK_ : 0, path);
        }
        if (mode == NetworkMode::off) return {ENOSYS_, true};
        if (number == B_necp_open) return p.files.addSocket({}, std::make_shared<Necp>());
        if (number == B_necp_client_action) {
            auto session = p.files.necp(a[0]);
            if (!session) return {p.files.contains(a[0]) ? 19u : uint32_t(EBADF_), true}; // ENODEV
            return session->action(p, a);
        }
        if (number == B_socketpair) {
            if (a[0] != 1 || (a[1] != 1 && a[1] != 2) || a[2]) return {EPROTONOSUPPORT_, true};
            int32_t descriptors[2];
            if (!p.accessible(a[3], sizeof descriptors, 2)) return {EFAULT_, true};
            auto result = GuestSocket::pair(p.files, a[1] == 1);
            if (result.error) return result;
            descriptors[0] = int32_t(result.value);
            descriptors[1] = int32_t(*result.second);
            p.memory.write(a[3], descriptors, sizeof descriptors);
            return {0};
        }
        if (number == B_socket) {
            if (a[0] == 1 && a[1] == 1 && !a[2]) {
                auto socket = std::make_shared<GuestSocket>(1);
                socket->localStream = true;
                return p.files.addSocket(std::move(socket));
            }
            if (a[0] != 2 && a[0] != 30) return {EAFNOSUPPORT_, true};
            // ioswine bsd_sock.c default_socket_proto: SOCK_DGRAM
            // defaults to IPPROTO_UDP for both Internet families.
            bool udp = a[1] == 2;
            if ((!udp && a[1] != 1) || (a[2] && a[2] != (udp ? 17u : 6u)))
                return {EPROTONOSUPPORT_, true};
            auto socket = std::make_shared<GuestSocket>(uint32_t(a[0]));
            socket->udp = udp;
            auto result = socket->open();
            return result.error ? result : p.files.addSocket(std::move(socket));
        }
        auto s = p.files.socket(fd);
        if (!s) return {uint32_t(p.files.contains(fd) ? ENOTSOCK_ : EBADF_), true};
        switch (number) {
        case B_connect: case B_connect_nocancel:
            if (s->localStream) {
                if (s->connected) return {56, true}; // EISCONN
                struct { uint8_t len, family; char path[104]; } local{};
                if (a[2] <= 2 || a[2] > sizeof local) return {EINVAL_, true};
                if (!p.copyIn(a[1], &local, a[2])) return {EFAULT_, true};
                if (local.family != 1) return {EAFNOSUPPORT_, true};
                std::string_view path(local.path, a[2] - 2);
                if (path.substr(0, path.find('\0')) != "/var/run/mDNSResponder") return {ENOENT_, true};
                if (p.ports.trace) std::fprintf(stderr, " /var/run/mDNSResponder");
                s->dns = std::make_unique<DnsSd>(mode, p.ports.trace);
                s->connected = true;
                return {0};
            }
            if (s->family == 1) return {EOPNOTSUPP_, true};
            return connect(p, fd, s, a[1], a[2]);
        case B_connectx: {
            if (s->family == 1) return {EOPNOTSUPP_, true};
            struct Endpoints {
                uint32_t interfaceIndex;
                uint64_t source;
                uint32_t sourceLength;
                uint64_t destination;
                uint32_t destinationLength;
            } endpoints;
            static_assert(sizeof(Endpoints) == 40);
            if (!p.copyIn(a[1], &endpoints, sizeof endpoints)) return {EFAULT_, true};
            if (endpoints.source || endpoints.sourceLength ||
                a[2] || a[3] || a[4] || a[5] || a[6] || a[7]) return {EOPNOTSUPP_, true};
            // Darwin lo0 is the only scoped interface this host represents
            // directly. connect() enforces the loopback destination before
            // Winsock can choose a route.
            if (endpoints.interfaceIndex &&
                (endpoints.interfaceIndex != 1 || mode != NetworkMode::loopback || s->udp))
                return {EOPNOTSUPP_, true};
            if (p.ports.trace && endpoints.interfaceIndex) std::fprintf(stderr, " connectx lo0");
            return connect(p, fd, s, endpoints.destination, endpoints.destinationLength);
        }
        case B_getsockname: case B_getpeername:
            return name(p, *s, number == B_getpeername, a[1], a[2]);
        case B_getsockopt: case B_setsockopt:
            return option(p, *s, number == B_setsockopt, a[1], a[2], a[3], a[4]);
        case B_shutdown:
            if (s->family == 1) return {EOPNOTSUPP_, true};
            if (a[1] > 2) return {EINVAL_, true};
            if (::shutdown(s->handle, int(a[1]))) return {GuestSocket::translate(), true};
            if (a[1] != 1) s->readClosed = true;
            if (a[1] != 0) s->writeClosed = true;
            return {0};
        case B_sendto: case B_sendto_nocancel: case B_recvfrom: case B_recvfrom_nocancel:
            if (a[4]) return {EOPNOTSUPP_, true};
            return transfer(p, fd, {{a[1], a[2]}}, number == B_sendto || number == B_sendto_nocancel, a[3]);
        case B_sendmsg: case B_sendmsg_nocancel: case B_recvmsg: case B_recvmsg_nocancel: {
            bool writing = number == B_sendmsg || number == B_sendmsg_nocancel;
            Message message;
            if (!p.copyIn(a[1], &message, sizeof message)) return {EFAULT_, true};
            if (writing && message.name) return {EOPNOTSUPP_, true};
            std::shared_ptr<GuestSocket> status;
            if (writing && message.controlLength) {
                // The only accepted SCM_RIGHTS payload is one virtual status
                // socket for a shared DNSService query. Never pass a host fd.
                struct { uint32_t length, level, type, fd; } rights;
                if (!s->dns || message.controlLength != sizeof rights) return {EOPNOTSUPP_, true};
                if (!p.copyIn(message.control, &rights, sizeof rights)) return {EFAULT_, true};
                if (rights.length != sizeof rights || rights.level != 0xffff || rights.type != 1)
                    return {EINVAL_, true};
                auto sender = p.files.socket(rights.fd);
                if (!sender || !(status = sender->statusReceiver())) return {EBADF_, true};
                if (!p.files.canSendFd(rights.fd)) return {EPERM_, true};
            }
            if (message.count < 1 || message.count > 1024) return {EINVAL_, true};
            std::vector<IoVec> vectors(message.count);
            if (!p.copyIn(message.vectors, vectors.data(), vectors.size() * sizeof(IoVec))) return {EFAULT_, true};
            return transfer(p, fd, std::move(vectors), writing, a[2], writing ? 0 : a[1], nullptr, status);
        }
        default: return {ENOSYS_, true};
        }
    }
};
} // namespace iuwp
