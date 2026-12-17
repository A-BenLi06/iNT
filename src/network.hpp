#pragma once
#include "files.hpp"
#include "kernel/gen/trap_names.inc"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <array>
#include <chrono>
#include <optional>
#include <utility>

namespace iuwp {
// Windows port of the Internet-address and stream subset of iDroid's
// kernel/bsd_net.cpp. Only TcpSocket owns a Winsock handle. Darwin fds and
// LP64 user structures never alias host descriptors or guest pointers.
class TcpSocket {
    struct Startup {
        WSADATA data{};
        int error = WSAStartup(MAKEWORD(2, 2), &data);
        ~Startup() { if (!error) WSACleanup(); }
    };
public:
    SOCKET handle = INVALID_SOCKET;
    uint32_t family;
    uint32_t error = 0, connectError = 0;
    bool connecting = false, connected = false, noSigpipe = false;
    bool readClosed = false, writeClosed = false;
    explicit TcpSocket(uint32_t family) : family(family) {}
    TcpSocket(const TcpSocket&) = delete;
    ~TcpSocket() { if (handle != INVALID_SOCKET) closesocket(handle); }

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
        static Startup startup;
        if (startup.error) return {translate(startup.error), true};
        handle = WSASocketW(family == 2 ? AF_INET : AF_INET6, SOCK_STREAM, IPPROTO_TCP,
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

    short ready(short events) {
        constexpr short input = 1 | 0x40, output = 4, failed = 8, hangup = 16;
        finishConnect();
        if (connecting) return 0;
        if (error) return failed | hangup;
        if (!connected) return 0;
        WSAPOLLFD watch{handle, short(POLLRDNORM | ((events & output) ? POLLWRNORM : 0)), 0};
        if (WSAPoll(&watch, 1, 0) == SOCKET_ERROR) return failed;
        short result = 0;
        if (watch.revents & (POLLERR | POLLNVAL)) {
            checkError();
            result |= failed;
        }
        if (watch.revents & POLLHUP) result |= hangup;
        if (watch.revents & POLLRDNORM) {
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
        if (!writeClosed && !(result & (failed | hangup)) && (watch.revents & POLLWRNORM)) result |= events & output;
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
        waits.emplace(thread, Waiting{std::move(attempt), deadline});
        blocking = true;
        return {0};
    }

    template<class P>
    Result connect(P& p, uint64_t fd, const std::shared_ptr<TcpSocket>& s, uint64_t address, uint32_t size) {
        using namespace idroid::darwin;
        static_assert(sizeof(sockaddr_in) == 16 && sizeof(sockaddr_in6) == 28);
        sockaddr_storage storage{};
        auto* bytes = reinterpret_cast<uint8_t*>(&storage);
        int len = s->family == 2 ? 16 : 28;
        if (size < uint32_t(len)) return {EINVAL_, true};
        if (!p.copyIn(address, bytes, len)) return {EFAULT_, true};
        if (bytes[1] != s->family) return {EAFNOSUPPORT_, true};
        storage.ss_family = s->family == 2 ? AF_INET : AF_INET6;
        if (mode == NetworkMode::loopback) {
            // Require literal 127/8 or ::1, including a zero IPv6 scope ID.
            static constexpr uint8_t loopback6[20] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
            bool local = s->family == 2 ? bytes[4] == 127 : !std::memcmp(bytes + 8, loopback6, 20);
            if (!local) return {EACCES_, true};
        }
        s->finishConnect();
        if (s->connecting) return {EALREADY_, true};
        if (s->connected) return {56, true}; // EISCONN
        s->error = s->connectError = 0;
        if (!::connect(s->handle, reinterpret_cast<sockaddr*>(&storage), len)) {
            s->connected = true;
            return {0};
        }
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK && e != WSAEINPROGRESS) return {TcpSocket::translate(e), true};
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
    static Result name(P& p, TcpSocket& s, bool peer, uint64_t address, uint64_t length) {
        sockaddr_storage storage{};
        auto* native = reinterpret_cast<sockaddr*>(&storage);
        int size = sizeof storage;
        if (peer ? ::getpeername(s.handle, native, &size) : ::getsockname(s.handle, native, &size))
            return {TcpSocket::translate(), true};
        auto* bytes = reinterpret_cast<uint8_t*>(&storage);
        bytes[0] = uint8_t(size);
        bytes[1] = uint8_t(s.family);
        return copyValue(p, address, length, bytes, size);
    }

    // Darwin constants follow ioswine libsystem_kernel/src/bsd_sock.c.
    template<class P>
    static Result option(P& p, TcpSocket& s, bool set, uint32_t level, uint32_t key,
                         uint64_t address, uint64_t length) {
        using namespace idroid::darwin;
        int value = 0, size = sizeof value;
        if (set) {
            if (uint32_t(length) < sizeof value) return {EINVAL_, true};
            if (!p.copyIn(address, &value, sizeof value)) return {EFAULT_, true};
        }
        if (level == 0xffff && key == 0x1022) {
            if (set) s.noSigpipe = value != 0;
            value = s.noSigpipe;
        } else if (!set && level == 0xffff && key == 0x1008) value = 1; // SO_TYPE
        else if (!set && level == 0xffff && key == 0x1007) {
            s.checkError();
            value = s.error;
            auto result = copyValue(p, address, length, &value, sizeof value);
            if (!result.error) s.error = 0;
            return result;
        } else {
            int native = 0;
            if (level == 6 && key == 1) native = TCP_NODELAY;
            if (level == 0xffff) {
                if (key == 8) native = SO_KEEPALIVE;
                if (key == 0x1001) native = SO_SNDBUF;
                if (key == 0x1002) native = SO_RCVBUF;
            }
            if (!native) return {ENOPROTOOPT_, true};
            auto* data = reinterpret_cast<char*>(&value);
            if (set ? ::setsockopt(s.handle, level, native, data, size)
                    : ::getsockopt(s.handle, level, native, data, &size))
                return {TcpSocket::translate(), true};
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
            std::map<TcpSocket*, short> observed;
            for (auto& e : entries) {
                if (auto socket = p.files.socket(e.fd)) observed[socket.get()] |= e.events;
            }
            for (auto& [socket, events] : observed) events = socket->ready(events);
            for (size_t i = 0; i < entries.size(); ++i) {
                auto& e = entries[i];
                e.returned = 0;
                if (e.fd < 0) continue;
                if (!p.files.contains(e.fd) || p.files.generation(e.fd) != original[i])
                    e.returned = 32; // POLLNVAL, including reuse while the guest slept
                else if (auto socket = p.files.socket(e.fd))
                    e.returned = observed.at(socket.get()) & (e.events | 8 | 16);
                else e.returned = e.events & (1 | 4 | 0x40); // regular files
                if (e.returned) ++ready;
            }
            if (!ready && Clock::now() < deadline) return {};
            if (!entries.empty() && !p.copyOut(address, entries.data(), entries.size() * sizeof(PollFd)))
                return Result{EFAULT_, true};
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
                    uint32_t flags = 0, uint64_t header = 0) {
        using namespace idroid::darwin;
        constexpr uint32_t peek = 2, dontWait = 0x80;
        if (flags & ~(dontWait | (writing ? 0 : peek))) return {EOPNOTSUPP_, true};
        // One host call can complete a short transfer. Never wait for the
        // next iovec after consuming bytes from the stream.
        uint64_t total = 0;
        for (auto& v : vectors) {
            if (v.length > INT64_MAX - total) return {EINVAL_, true};
            total += v.length;
        }
        if (!total) return {0};
        int count = int(std::min<uint64_t>(total, 65536));
        bool immediate = p.files.nonblocking(fd) || (flags & dontWait);
        return defer(p.current, [&p, fd, generation = p.files.generation(fd), writing, flags, header,
                                 immediate, count, vectors = std::move(vectors),
                                 bytes = std::vector<char>{}]() mutable -> std::optional<Result> {
            auto socket = p.files.socket(fd);
            if (!socket || p.files.generation(fd) != generation) return Result{EBADF_, true};
            if (!bytes.empty() && !socket->ready(writing ? 4 : 1)) return {};
            if (socket->error) return Result{std::exchange(socket->error, 0), true};
            if (writing && socket->writeClosed) return Result{EPIPE_, true};
            if (!writing && socket->readClosed) return Result{0};
            if (header && !p.accessible(header, sizeof(Message), 2)) return Result{EFAULT_, true};
            // A different guest thread can unmap buffers during a wait.
            // Validate the entire scatter list before consuming any bytes.
            bytes.resize(count);
            int cursor = 0;
            for (auto& v : vectors) {
                int n = int(std::min<uint64_t>(v.length, count - cursor));
                if (n && !p.accessible(v.base, n, writing ? 1 : 2)) return Result{EFAULT_, true};
                if (writing && n) p.memory.read(v.base, bytes.data() + cursor, n);
                cursor += n;
                if (cursor == count) break;
            }
            int n = writing ? ::send(socket->handle, bytes.data(), count, 0)
                            : ::recv(socket->handle, bytes.data(), count, flags & peek ? MSG_PEEK : 0);
            if (n == SOCKET_ERROR) {
                int error = WSAGetLastError();
                if (error == WSAEWOULDBLOCK && !immediate) return {};
                return Result{TcpSocket::translate(error), true};
            }
            if (!writing) {
                cursor = 0;
                for (auto& v : vectors) {
                    int part = int(std::min<uint64_t>(v.length, n - cursor));
                    if (part) p.memory.write(v.base, bytes.data() + cursor, part);
                    cursor += part;
                    if (cursor == n) break;
                }
                if (!n) socket->readClosed = true;
                if (header) {
                    uint32_t zero = 0;
                    p.memory.write(header + offsetof(Message, nameLength), &zero, sizeof zero);
                    uint64_t result = 0;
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
        if (mode == NetworkMode::off) return {ENOSYS_, true};
        if (number == B_socket) {
            if (a[0] != 2 && a[0] != 30) return {EAFNOSUPPORT_, true};
            if (a[1] != 1 || (a[2] && a[2] != 6)) return {EPROTONOSUPPORT_, true};
            auto socket = std::make_shared<TcpSocket>(uint32_t(a[0]));
            auto result = socket->open();
            return result.error ? result : p.files.addSocket(std::move(socket));
        }
        if (number == B_poll || number == B_poll_nocancel) return poll(p, a[0], a[1], a[2]);
        auto fd = a[0];
        auto s = p.files.socket(fd);
        if (!s) return {uint32_t(p.files.contains(fd) ? ENOTSOCK_ : EBADF_), true};
        switch (number) {
        case B_connect: case B_connect_nocancel:
            return connect(p, fd, s, a[1], a[2]);
        case B_connectx: {
            struct Endpoints {
                uint32_t interfaceIndex;
                uint64_t source;
                uint32_t sourceLength;
                uint64_t destination;
                uint32_t destinationLength;
            } endpoints;
            static_assert(sizeof(Endpoints) == 40);
            if (!p.copyIn(a[1], &endpoints, sizeof endpoints)) return {EFAULT_, true};
            if (endpoints.interfaceIndex || endpoints.source || endpoints.sourceLength ||
                a[2] || a[3] || a[4] || a[5] || a[6] || a[7]) return {EOPNOTSUPP_, true};
            return connect(p, fd, s, endpoints.destination, endpoints.destinationLength);
        }
        case B_getsockname: case B_getpeername:
            return name(p, *s, number == B_getpeername, a[1], a[2]);
        case B_getsockopt: case B_setsockopt:
            return option(p, *s, number == B_setsockopt, a[1], a[2], a[3], a[4]);
        case B_shutdown:
            if (a[1] > 2) return {EINVAL_, true};
            if (::shutdown(s->handle, int(a[1]))) return {TcpSocket::translate(), true};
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
            if (writing && (message.name || message.controlLength)) return {EOPNOTSUPP_, true};
            if (message.count < 1 || message.count > 1024) return {EINVAL_, true};
            std::vector<IoVec> vectors(message.count);
            if (!p.copyIn(message.vectors, vectors.data(), vectors.size() * sizeof(IoVec))) return {EFAULT_, true};
            return transfer(p, fd, std::move(vectors), writing, a[2], writing ? 0 : a[1]);
        }
        default: return {ENOSYS_, true};
        }
    }
};
} // namespace iuwp
