// SPDX-License-Identifier: GPL-3.0-or-later
// Pending errors follow the refused() test in iDroid tests/guest/network.c.
#include "calls.h"
#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

enum {
    close_fd = 6, recvfrom = 29, getpeername = 31, fcntl = 92, socket = 97, connect = 98,
    setsockopt = 105, getsockopt = 118, readv = 120, writev = 121, sendto = 133,
    shutdown = 134, pread = 153, lseek = 199, poll = 230, fstat = 339,
    EBADF = 9, EACCES = 13, EFAULT = 14, EINVAL = 22, ESPIPE = 29, EPIPE = 32, EAGAIN = 35,
    EINPROGRESS = 36, ENOTSOCK = 38, ECONNREFUSED = 61, ENOSYS = 78
};
struct pollfd { int fd; short events, returned; };
struct iovec { void *base; word size; };

static int pending(int fd, int expected) {
    int value = -1;
    unsigned size = sizeof value;
    return !call(getsockopt, fd, 0xffff, 0x1007, (word)&value, (word)&size, 0) &&
           size == 4 && value == expected;
}

int main(int argc, char **argv) {
    CHECK(argc == 2 || argc == 3);
    int mode = argv[1][0];
    long fd = call(socket, 2, 1, 6, 0, 0, 0);
    if (mode == 'o') {
        CHECK(fd == -ENOSYS);
        CHECK(call(socket, 2, 2, 17, 0, 0, 0) == -ENOSYS);
        return 0;
    }
    CHECK(fd >= 3);
    unsigned char v4[16] = {16, 2, 0, 80, 127, 0, 0, 1};
    if (mode == 'p') {
        CHECK(call(connect, 1, (word)v4, 16, 0, 0, 0) == -ENOTSOCK);
        CHECK(call(connect, -1, (word)v4, 16, 0, 0, 0) == -EBADF);
        CHECK(call(connect, fd, 0, 16, 0, 0, 0) == -EFAULT);
        CHECK(call(connect, fd, (word)v4, 15, 0, 0, 0) == -EINVAL);
        CHECK(call(lseek, fd, 0, 0, 0, 0, 0) == -ESPIPE);
        CHECK(call(pread, fd, (word)v4, 1, 0, 0, 0) == -ESPIPE);
        unsigned char stat[256];
        CHECK(!call(fstat, fd, (word)stat, 0, 0, 0, 0));
        CHECK((stat[5] & 0xf0) == 0xc0);
        unsigned char documentation[16] = {16, 2, 0, 80, 192, 0, 2, 1};
        CHECK(call(connect, fd, (word)documentation, 16, 0, 0, 0) == -EACCES);
        CHECK(!call(close_fd, fd, 0, 0, 0, 0, 0));
        CHECK(call(socket, 30, 1, 0, 0, 0, 0) == fd);
        unsigned char mapped[28] = {28, 30, 0, 80, [18] = 255, 255, 192, 0, 2, 1};
        CHECK(call(connect, fd, (word)mapped, 28, 0, 0, 0) == -EACCES);
        unsigned char scoped[28] = {28, 30, 0, 80, [23] = 1, 1};
        CHECK(call(connect, fd, (word)scoped, 28, 0, 0, 0) == -EACCES);
        int udp = call(socket, 2, 2, 0, 0, 0, 0);
        CHECK(udp >= 3 && call(connect, udp, (word)documentation, 16, 0, 0, 0) == -EACCES);
        udp = call(socket, 30, 2, 17, 0, 0, 0);
        CHECK(udp >= 3 && call(connect, udp, (word)mapped, 28, 0, 0, 0) == -EACCES);
        CHECK(!call(poll, 0, 0, 10, 0, 0, 0));
        return 0;
    }

    CHECK(argc == 3);
    unsigned port = 0;
    for (const char *p = argv[2]; *p; ++p) {
        CHECK(*p >= '0' && *p <= '9');
        port = port * 10 + *p - '0';
        CHECK(port <= 65535);
    }
    CHECK(port);
    v4[2] = port >> 8;
    v4[3] = port;
    struct pollfd watch = {fd, 4, 0};
    if (mode == 'r') {
        CHECK(!call(fcntl, fd, 4, 4, 0, 0, 0));
        CHECK(call(connect, fd, (word)v4, 16, 0, 0, 0) == -EINPROGRESS);
        CHECK(call(poll, (word)&watch, 1, 6000, 0, 0, 0) == 1 && (watch.returned & 8));
        CHECK(call(poll, (word)&watch, 1, 0, 0, 0, 0) == 1 && (watch.returned & 8));
        CHECK(pending(fd, ECONNREFUSED) && pending(fd, 0));
        return 0;
    }
    CHECK(!call(connect, fd, (word)v4, 16, 0, 0, 0));
    unsigned len = 2;
    unsigned char addr[4] = {0, 0, 42, 42};
    CHECK(!call(getpeername, fd, (word)addr, (word)&len, 0, 0, 0));
    CHECK(len == 16 && addr[0] == 16 && addr[1] == 2 && addr[2] == 42 && addr[3] == 42);
    int one = 1;
    CHECK(!call(setsockopt, fd, 6, 1, (word)&one, 4, 0));
    watch.events = 1;
    CHECK(!call(poll, (word)&watch, 1, 25, 0, 0, 0) && !watch.returned);
    char buf[8];
    CHECK(call(recvfrom, fd, (word)buf, 1, 0x80, 0, 0) == -EAGAIN);
    char request[] = "ping";
    struct iovec msg[] = {{request, 3}, {request + 3, 1}};
    CHECK(call(writev, fd, (word)msg, 2, 0, 0, 0) == 4);
    CHECK(call(sendto, fd, (word)"\n", 1, 0, 0, 0) == 1);
    CHECK(!call(shutdown, fd, 1, 0, 0, 0, 0));
    CHECK(output(fd, "x", 1) == -EPIPE);
    CHECK(call(recvfrom, fd, (word)buf, 1, 2, 0, 0) == 1 && buf[0] == 'p');
    struct iovec parts[] = {{buf, 2}, {buf + 2, 6}};
    long n = call(readv, fd, (word)parts, 2, 0, 0, 0);
    CHECK(n > 0);
    while (n < 5) {
        long more = call(3, fd, (word)(buf + n), sizeof buf - n, 0, 0, 0);
        CHECK(more > 0);
        n += more;
    }
    CHECK(n == 5);
    for (unsigned i = 0; i < 5; ++i) CHECK(buf[i] == "pong\n"[i]);
    CHECK(!call(3, fd, (word)buf, sizeof buf, 0, 0, 0));
    return 0;
}
