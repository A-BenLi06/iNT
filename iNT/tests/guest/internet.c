// SPDX-License-Identifier: GPL-3.0-or-later
// Direct-trap counterpart of iDroid a64df1ce tests/guest/network.c, http().
// The server is supplied by the test harness and always lives on loopback.
#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    close_fd = 6, recvmsg = 27, sendmsg = 28, dup = 41, fcntl = 92, socket = 97,
    setsockopt = 105, getsockopt = 118, poll = 230, connectx = 447,
    AF_INET = 2, AF_INET6 = 30, SOCK_STREAM = 1,
    SOL_SOCKET = 0xffff, SO_ERROR = 0x1007, SO_NOSIGPIPE = 0x1022,
    F_GETFL = 3, F_SETFL = 4, O_NONBLOCK = 4, EBADF = 9, EACCES = 13, EAGAIN = 35, EINPROGRESS = 36,
    EOPNOTSUPP = 102,
    POLLIN = 1, POLLOUT = 4, POLLERR = 8, POLLHUP = 16, POLLNVAL = 32
};

struct endpoints {
    unsigned interface;
    const void *src;
    unsigned src_len;
    const void *dst;
    unsigned dst_len;
};
struct iovec { void *base; word len; };
struct msghdr {
    void *name;
    unsigned name_len;
    struct iovec *iov;
    int count;
    void *control;
    unsigned control_len;
    int flags;
};
struct pollfd { int fd; short events, revents; };
_Static_assert(sizeof(struct endpoints) == 40 && sizeof(struct msghdr) == 48 &&
               sizeof(struct pollfd) == 8, "Darwin LP64 socket ABI");

static int ready(int fd, short events) {
    struct pollfd p = {fd, events, 0};
    if (call(poll, (word)&p, 1, 3000, 0, 0, 0) != 1 || (p.revents & (POLLERR | POLLNVAL))) return 0;
    return (p.revents & events) || (events == POLLIN && (p.revents & POLLHUP));
}

static int option(int fd, int name, int expected) {
    int value = -1;
    unsigned len = sizeof value;
    return !call(getsockopt, fd, SOL_SOCKET, name, (word)&value, (word)&len, 0) &&
           len == sizeof value && value == expected;
}

static int equal(const char *a, const char *b, unsigned count) {
    for (unsigned i = 0; i < count; ++i) if (a[i] != b[i]) return 0;
    return 1;
}

static int datagrams(const unsigned char *server) {
    enum { connect = 98, sendto = 133, recvfrom = 29, MSG_TRUNC = 16 };
    int fd = call(socket, server[1], 2, server[1] == AF_INET ? 0 : 17, 0, 0, 0);
    CHECK(fd >= 3 && option(fd, 0x1008, 2));
    CHECK(call(socket, server[1], 2, 6, 0, 0, 0) == -43);
    CHECK(call(sendto, fd, 0, 0, 0, 0, 0) == -57);
    CHECK(!call(connect, fd, (word)server, server[0], 0, 0, 0));
    CHECK(call(sendto, fd, 0, 70000, 0, 0, 0) == -40);
    CHECK(call(sendto, fd, 0, 0, 0, (word)server, server[0]) == -102);
    char data[8] = "packet";
    CHECK(call(recvfrom, fd, (word)data, sizeof data, 0x80, 0, 0) == -EAGAIN);
    struct iovec parts[] = {{data, 2}, {data + 2, 4}};
    struct msghdr msg = {.iov = parts, .count = 2};
    CHECK(call(sendmsg, fd, (word)&msg, 0, 0, 0, 0) == 6);
    CHECK(!call(sendto, fd, 0, 0, 0, 0, 0));
    CHECK(ready(fd, POLLIN));
    msg.count = 1;
    CHECK(call(recvmsg, fd, (word)&msg, 2, 0, 0, 0) == 2);
    CHECK(msg.flags == MSG_TRUNC && equal(data, "ab", 2));
    msg.count = 2;
    CHECK(call(recvmsg, fd, (word)&msg, 0, 0, 0, 0) == 6);
    CHECK(msg.flags == MSG_TRUNC && equal(data, "abcdef", 6));
    CHECK(!call(recvfrom, fd, (word)data, sizeof data, 0, 0, 0));
    CHECK(call(recvfrom, fd, (word)data, sizeof data, 0, 0, 0) == 3 && equal(data, "end", 3));
    return 0;
}

int main(int argc, char **argv) {
    CHECK(argc == 2 || argc == 3);
    unsigned port = 0;
    for (const char *p = argv[1]; *p; ++p) {
        CHECK(*p >= '0' && *p <= '9');
        port = port * 10 + (*p - '0');
        CHECK(port <= 65535);
    }
    CHECK(port);
    unsigned char v4[16] = {16, AF_INET, port >> 8, port, 127, 0, 0, 1};
    unsigned char v6[28] = {28, AF_INET6, port >> 8, port, [23] = 1};
    const unsigned char *server = argc == 3 && argv[2][0] == '6' ? v6 : v4;
    if (argc == 3 && argv[2][1] == 'u') return datagrams(server);
    struct endpoints ep = {.dst = server, .dst_len = server[0]};
    int original = call(socket, server[1], SOCK_STREAM, 0, 0, 0, 0);
    CHECK(original >= 3);
    int fd = call(dup, original, 0, 0, 0, 0, 0);
    CHECK(fd >= 3 && fd != original);
    CHECK(!call(fcntl, original, F_SETFL, O_NONBLOCK, 0, 0, 0));
    long flags = call(fcntl, fd, F_GETFL, 0, 0, 0, 0);
    CHECK(flags >= 0 && (flags & O_NONBLOCK));
    int enabled = 1;
    CHECK(!call(setsockopt, fd, SOL_SOCKET, SO_NOSIGPIPE, (word)&enabled, sizeof enabled, 0));
    CHECK(option(original, SO_NOSIGPIPE, 1));

    if (argc == 3 && argv[2][1] == 's') {
        ep.interface = 2;
        CHECK(call8(connectx, original, (word)&ep, 0, 0, 0, 0, 0, 0) == -EOPNOTSUPP);
        ep.interface = 1;
        unsigned char outside4[16] = {16, AF_INET, port >> 8, port, 192, 0, 2, 1};
        unsigned char outside6[28] = {28, AF_INET6, port >> 8, port, [8] = 0x20, 1, 0xd, 0xb8, [23] = 1};
        ep.dst = server[1] == AF_INET6 ? outside6 : outside4;
        CHECK(call8(connectx, original, (word)&ep, 0, 0, 0, 0, 0, 0) == -EACCES);
        ep.dst = server;
    }
    // Begin on one descriptor, then finish and perform all I/O on its alias.
    long result = call8(connectx, original, (word)&ep, 0, 0, 0, 0, 0, 0);
    CHECK(result == 0 || result == -EINPROGRESS);
    CHECK(!call(close_fd, original, 0, 0, 0, 0, 0));
    struct pollfd invalid[] = {{-1, POLLIN, -1}, {original, POLLOUT, -1}};
    CHECK(call(poll, (word)invalid, 2, 0, 0, 0, 0) == 1);
    CHECK(!invalid[0].revents && invalid[1].revents == POLLNVAL);
    CHECK(ready(fd, POLLOUT));
    CHECK(option(fd, SO_ERROR, 0));

    char request[] = "GET /iuwp HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    struct iovec parts[] = {{request, 4}, {request + 4, sizeof request - 5}};
    struct msghdr msg = {.iov = parts, .count = 2};
    CHECK(call(sendmsg, fd, (word)&msg, 0, 0, 0, 0) == sizeof request - 1);

    char response[2048];
    unsigned used = 0;
    for (;;) {
        CHECK(ready(fd, POLLIN));
        unsigned left = sizeof response - used;
        CHECK(left > 0);
        struct iovec dst[] = {{response + used, 1}, {response + used + 1, left > 16 ? 15 : left - 1}};
        struct msghdr reply = {.iov = dst, .count = 2};
        long n = call(recvmsg, fd, (word)&reply, 0, 0, 0, 0);
        if (n == -EAGAIN) continue;
        CHECK(n >= 0 && n <= 16 && n <= left);
        if (!n) break;
        used += n;
    }
    CHECK(!call(close_fd, fd, 0, 0, 0, 0, 0));
    CHECK(call(close_fd, fd, 0, 0, 0, 0, 0) == -EBADF);
    CHECK(used >= 13 && (equal(response, "HTTP/1.0 200 ", 13) || equal(response, "HTTP/1.1 200 ", 13)));
    const char body[] = "iUWP HTTP ok\n";
    unsigned i = 13;
    while (i + 4 <= used && !equal(response + i, "\r\n\r\n", 4)) ++i;
    CHECK(i + 4 + sizeof body - 1 == used && equal(response + i + 4, body, sizeof body - 1));
    CHECK(output(1, "internet ok\n", 12) == 12);
    return 0;
}
