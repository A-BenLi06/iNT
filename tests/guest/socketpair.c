// In-process Darwin datagrams only. No listener, host address or DNS.
#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    read = 3, close_fd = 6, recvfrom = 29, dup = 41, ioctl = 54, fcntl = 92,
    select = 93, sendto = 133, socketpair = 135, poll = 230,
    AF_UNIX = 1, SOCK_DGRAM = 2, MSG_PEEK = 2, FIONBIO = 0x8004667e,
    F_GETFL = 3, O_NONBLOCK = 4, POLLIN = 1, POLLOUT = 4, EBADF = 9, EAGAIN = 35
};

struct bits { unsigned low, high; }; // Darwin groups fd_set bits in 32s.
struct timeval { long seconds; int microseconds; };
struct pollfd { int fd; short events, revents; };
_Static_assert(sizeof(struct bits) == 8 && sizeof(struct timeval) == 16 &&
               sizeof(struct pollfd) == 8, "Darwin LP64 select and poll");

static long select_now(int nfds, struct bits *r, struct bits *w, struct bits *e) {
    struct timeval now = {0, 0};
    return call(select, nfds, (word)r, (word)w, (word)e, (word)&now, 0);
}

static long close(int fd) { return call(close_fd, fd, 0, 0, 0, 0, 0); }

int main(void) {
    int sv[2] = {-1, -1};
    CHECK(!call(socketpair, AF_UNIX, SOCK_DGRAM, 0, (word)sv, 0, 0));
    int a = sv[0];
    CHECK(a >= 3 && a < 32 && sv[1] >= 3 && sv[1] < 32 && a != sv[1]);

    // Put the peer in the second fd_set word without assuming dup2 support.
    int aliases[32], n = 0, b;
    for (;;) {
        b = call(dup, sv[1], 0, 0, 0, 0, 0);
        CHECK(b >= 3 && b < 64 && n < 32);
        if (b >= 32) break;
        aliases[n++] = b;
    }
    while (n) CHECK(!close(aliases[--n]));
    int one = 1;
    CHECK(!call(ioctl, sv[1], FIONBIO, (word)&one, 0, 0, 0));
    long flags = call(fcntl, b, F_GETFL, 0, 0, 0, 0);
    CHECK(flags >= 0 && (flags & O_NONBLOCK));
    CHECK(!close(sv[1]));
    char buf[8];
    CHECK(call(read, b, (word)buf, sizeof buf, 0, 0, 0) == -EAGAIN);

    struct bits both = {1u << a, 1u << (b - 32)};
    struct bits r = both, w = both, e = both;
    CHECK(select_now(b + 1, &r, &w, &e) == 2);
    CHECK(!r.low && !r.high && !e.low && !e.high && w.low == both.low && w.high == both.high);
    // A positive timeout must actually park, even on a nonblocking descriptor.
    struct timeval wait = {0, 20000};
    r = both;
    word start = call(-3, 0, 0, 0, 0, 0, 0);
    CHECK(!call(select, b + 1, (word)&r, 0, 0, (word)&wait, 0));
    CHECK((word)call(-3, 0, 0, 0, 0, 0, 0) - start >= 20 * 24000); // 24 MHz
    CHECK(!r.low && !r.high);

    CHECK(output(a, "abcde", 5) == 5);
    CHECK(call(sendto, a, (word)"xy", 2, 0, 0, 0) == 2);
    r = both;
    CHECK(select_now(b + 1, &r, 0, 0) == 1 && !r.low && r.high == both.high);
    CHECK(output(b, "!", 1) == 1);
    r = w = both;
    CHECK(select_now(b + 1, &r, &w, 0) == 4); // select counts bits, poll counts descriptors
    CHECK(r.low == both.low && r.high == both.high && w.low == both.low && w.high == both.high);
    struct pollfd watch[] = {{a, POLLIN | POLLOUT, 0}, {b, POLLIN | POLLOUT, 0}};
    CHECK(call(poll, (word)watch, 2, 0, 0, 0, 0) == 2);
    CHECK(watch[0].revents == watch[0].events && watch[1].revents == watch[1].events);

    // A short peek leaves the first datagram intact. A short read discards
    // the rest of that datagram, but cannot consume any of the next one.
    CHECK(call(recvfrom, b, (word)buf, 2, MSG_PEEK, 0, 0) == 2 && buf[0] == 'a' && buf[1] == 'b');
    CHECK(call(read, b, (word)buf, 3, 0, 0, 0) == 3);
    CHECK(buf[0] == 'a' && buf[1] == 'b' && buf[2] == 'c');
    CHECK(call(recvfrom, b, (word)buf, sizeof buf, 0, 0, 0) == 2 && buf[0] == 'x' && buf[1] == 'y');
    CHECK(call(recvfrom, b, (word)buf, sizeof buf, 0, 0, 0) == -EAGAIN);
    CHECK(call(read, a, (word)buf, sizeof buf, 0, 0, 0) == 1 && buf[0] == '!');
    watch[0].events = watch[1].events = POLLIN;
    CHECK(!call(poll, (word)watch, 2, 0, 0, 0, 0) && !watch[0].revents && !watch[1].revents);
    CHECK(!close(b));
    r = both;
    CHECK(select_now(b + 1, &r, 0, 0) == -EBADF);
    CHECK(!close(a));
    CHECK(output(1, "socketpair ok\n", 14) == 14);
    return 0;
}
