// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/host/dnssd_test.c, send_legacy_query
// and read_legacy_any. iOS 27.3 uses GetAddrInfo (15) on a shared connection.
#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
typedef unsigned char byte;
enum {
    close_fd = 6, sendmsg = 28, recvfrom = 29, socket = 97, connect = 98,
    sendto = 133, socketpair = 135, AF_UNIX = 1, SOCK_STREAM = 1,
    SOL_SOCKET = 0xffff, SCM_RIGHTS = 1, HEADER = 28, NO_RECORD = -65554
};
struct iovec { const void *base; word length; };
struct rights { unsigned length; int level, type, fd; };
struct msghdr {
    void *name;
    unsigned name_len;
    struct iovec *iov;
    int count;
    struct rights *control;
    unsigned control_len;
    int flags;
};
_Static_assert(sizeof(struct msghdr) == 48 && sizeof(struct rights) == 16, "Darwin LP64 SCM_RIGHTS");

static unsigned be16(const byte *p) { return (p[0] << 8) | p[1]; }
static unsigned be32(const byte *p) { return (be16(p) << 16) | be16(p + 2); }
static long close(int fd) { return call(close_fd, fd, 0, 0, 0, 0, 0); }

// Short reads must preserve the rest of both the status and record streams.
static int receive(int fd, byte *data, unsigned size) {
    while (size) {
        unsigned part = size < 3 ? size : 3;
        long n = call(recvfrom, fd, (word)data, part, 0, 0, 0);
        if (n <= 0 || n > part) return 0;
        data += n;
        size -= n;
    }
    return 1;
}

static int query(int fd, byte context, const char *name, int missing) {
    // Version, body length, flags, operation, opaque 8-byte context, index.
    byte packet[96] = {[3] = 1, [15] = 15, [16] = context};
    byte *body = packet + HEADER;
    // Empty control path, flags 0xc000d000, interface 0, protocols, hostname.
    body[1] = 0xc0;
    body[3] = 0xd0;
    body[12] = missing ? 1 : 0; // IPv4 only for the negative query.
    unsigned len = 0;
    while (name[len]) {
        CHECK(HEADER + 13 + len + 1 < sizeof packet);
        body[13 + len] = name[len];
        ++len;
    }
    packet[7] = 14 + len;
    int pair[2];
    CHECK(!call(socketpair, AF_UNIX, SOCK_STREAM, 0, (word)pair, 0, 0));
    unsigned first = HEADER + packet[7] - 1;
    CHECK(call(sendto, fd, (word)packet, first, 0, 0, 0) == first);
    // libsystem_dnssd sends the terminating NUL with the status descriptor.
    struct iovec last = {packet + first, 1};
    struct rights control = {sizeof control, SOL_SOCKET, SCM_RIGHTS, pair[1]};
    struct msghdr msg = {.iov = &last, .count = 1, .control = &control, .control_len = sizeof control};
    CHECK(call(sendmsg, fd, (word)&msg, 0, 0, 0, 0) == 1);
    CHECK(!close(pair[1]));
    byte status[4];
    CHECK(receive(pair[0], status, sizeof status) && !be32(status));
    CHECK(!close(pair[0]));

    unsigned found = 0;
    for (int remaining = missing ? 1 : 2; remaining; --remaining) {
        byte header[HEADER], reply[128];
        CHECK(receive(fd, header, sizeof header));
        CHECK(be32(header) == 1 && be32(header + 12) == 72);
        for (unsigned i = 16; i < 24; ++i) CHECK(header[i] == packet[i]);
        unsigned size = be32(header + 4);
        CHECK(size >= 12 && size <= sizeof reply && receive(fd, reply, size));
        CHECK((int)be32(reply + 8) == (missing ? NO_RECORD : 0));
        if (missing) break;
        CHECK((be32(reply) & 3) == (remaining == 2 ? 3u : 2u)); // Add | MoreComing
        CHECK(size >= 12 + len + 2 + 10);
        for (unsigned i = 0; i < len; ++i) CHECK(reply[12 + i] == name[i]);
        CHECK(reply[12 + len] == '.' && !reply[13 + len]);
        const byte *rr = reply + 14 + len;
        unsigned type = be16(rr), bytes = be16(rr + 4);
        CHECK(be16(rr + 2) == 1 && size == 14 + len + 10 + bytes); // IN, data, TTL
        if (type == 1) {
            CHECK(bytes == 4 && be32(rr + 6) == 0x7f000001);
            found |= 1;
        } else {
            CHECK(type == 28 && bytes == 16);
            for (unsigned i = 0; i < 15; ++i) CHECK(rr[6 + i] == 0);
            CHECK(rr[21] == 1);
            found |= 2;
        }
    }
    CHECK(missing || found == 3);
    packet[7] = 0;
    packet[15] = 63; // Cancel only this context on the shared channel.
    CHECK(call(sendto, fd, (word)packet, HEADER, 0, 0, 0) == HEADER);
    return 0;
}

int main(void) {
    struct { byte length, family; char path[104]; } addr = {0, AF_UNIX, "/var/run/mDNSResponderX"};
    int fd = call(socket, AF_UNIX, SOCK_STREAM, 0, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK(call(connect, fd, (word)&addr, sizeof addr, 0, 0, 0) < 0);
    CHECK(!close(fd));
    addr.path[sizeof "/var/run/mDNSResponder" - 1] = 0;
    fd = call(socket, AF_UNIX, SOCK_STREAM, 0, 0, 0, 0);
    CHECK(fd >= 3 && !call(connect, fd, (word)&addr, sizeof addr, 0, 0, 0));
    const byte start[HEADER] = {[3] = 1, [15] = 1};
    byte status[4];
    CHECK(call(sendto, fd, (word)start, HEADER, 0, 0, 0) == HEADER);
    CHECK(receive(fd, status, sizeof status) && !be32(status));
    int result = query(fd, 1, "localhost", 0);
    if (!result) result = query(fd, 2, "missing.invalid", 1);
    if (result) return result;
    CHECK(!close(fd));
    CHECK(output(1, "dnssd ok\n", 9) == 9);
    return 0;
}
