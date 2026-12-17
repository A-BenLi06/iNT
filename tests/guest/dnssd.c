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
    SOL_SOCKET = 0xffff, SCM_RIGHTS = 1, HEADER = 28, NO_RECORD = -65554,
    UNSUPPORTED = -65544, BAD_PARAM = -65540, QUERY_RECORD = 8, GET_ADDR_INFO = 15
};
enum answer_kind { DUAL_STACK, MISSING, IPV4 };
enum option { DEFAULT, LOCAL_ONLY, BAD_FLAGS, UNKNOWN_TAG, SHORT_TLV, ALLOW_FAILOVER };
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

static int cancel(int fd, word context) {
    byte packet[HEADER] = {[3] = 1, [15] = 63};
    __builtin_memcpy(packet + 16, &context, 8);
    CHECK(call(sendto, fd, (word)packet, HEADER, 0, 0, 0) == HEADER);
    return 0;
}

// Negative values are the DNS-SD status. Positive values identify a failed check.
static int submit(int fd, word context, byte op, const char *name, int ipv4, enum option option) {
    // Version, body length, flags, operation, opaque 8-byte context, index.
    byte packet[HEADER + 14 + 254 + 8];
    __builtin_memset(packet, 0, HEADER + 13);
    packet[3] = 1;
    packet[15] = op;
    __builtin_memcpy(packet + 16, &context, 8);
    byte *body = packet + HEADER;
    // Both bodies start with an empty control path, flags and interface index.
    unsigned pos = 9;
    if (op == GET_ADDR_INFO) {
        body[1] = 0xc0;
        body[3] = 0xd0;
        body[12] = ipv4;
        pos = 13;
    } else {
        body[2] = 1;
        body[3] = 0x50;
    }
    if (option == BAD_FLAGS) body[4] |= 1;
    if (option == LOCAL_ONLY) __builtin_memset(body + 5, 0xff, 4);
    unsigned len = 0;
    while (name[len]) {
        CHECK(len < 254);
        body[pos++] = name[len++];
    }
    CHECK(len && (len <= 253 || name[len - 1] == '.'));
    body[pos++] = 0;
    if (op == QUERY_RECORD) {
        body[pos++] = 0; body[pos++] = 1; // A
        body[pos++] = 0; body[pos++] = 1; // IN
    }
    if (option == ALLOW_FAILOVER || option == UNKNOWN_TAG || option == SHORT_TLV) {
        // ioswine send_legacy_query appends network-order TLVs after type/class.
        const byte attr[8] = {0, option == UNKNOWN_TAG ? 99 : 4, 0, 4, 0, 0, 0, 1};
        packet[11] = 2;
        __builtin_memcpy(body + pos, attr, sizeof attr);
        pos += sizeof attr - (option == SHORT_TLV);
    }
    packet[6] = pos >> 8;
    packet[7] = pos;
    int pair[2];
    CHECK(!call(socketpair, AF_UNIX, SOCK_STREAM, 0, (word)pair, 0, 0));
    unsigned first = HEADER + pos - 1;
    CHECK(call(sendto, fd, (word)packet, first, 0, 0, 0) == first);
    // libsystem_dnssd sends the final byte with the status descriptor.
    struct iovec last = {packet + first, 1};
    struct rights control = {sizeof control, SOL_SOCKET, SCM_RIGHTS, pair[1]};
    struct msghdr msg = {.iov = &last, .count = 1, .control = &control, .control_len = sizeof control};
    CHECK(call(sendmsg, fd, (word)&msg, 0, 0, 0, 0) == 1);
    CHECK(!close(pair[1]));
    byte status[4];
    CHECK(receive(pair[0], status, sizeof status));
    CHECK(!close(pair[0]));
    return (int)be32(status);
}

// Distinguish requests even when their low 32 context bits agree.
static const word cancelled = 0x3333333301020304ul, followup = 0x4444444401020304ul;

static int query(int fd, word context, byte op, const char *name, enum answer_kind kind,
                 unsigned expected, enum option option) {
    int status = submit(fd, context, op, name, kind != DUAL_STACK, option);
    if (status > 0) return status;
    CHECK(!status);
    unsigned len = 0, found = 0, count = 0;
    while (name[len]) ++len;
    if (name[len - 1] == '.') --len;
    for (;;) {
        byte header[HEADER], reply[320];
        CHECK(receive(fd, header, sizeof header));
        CHECK(be32(header) == 1 && be32(header + 12) == (op == GET_ADDR_INFO ? 72u : 68u));
        word actual;
        __builtin_memcpy(&actual, header + 16, 8);
        unsigned size = be32(header + 4);
        CHECK(size >= 12 && size <= sizeof reply && receive(fd, reply, size));
        // Cancellation need not retract a response already in the receive queue.
        if (context == followup && actual == cancelled) continue;
        CHECK(actual == context);
        CHECK((int)be32(reply + 8) == (kind == MISSING ? NO_RECORD : 0));
        if (kind == MISSING) break;
        unsigned flags = be32(reply);
        CHECK(flags & 2); // Add
        if (kind == DUAL_STACK) CHECK((flags & 1) == (count == 0));
        CHECK(size >= 12 + len + 2 + 10);
        for (unsigned i = 0; i < len; ++i) CHECK(reply[12 + i] == name[i]);
        CHECK(reply[12 + len] == '.' && !reply[13 + len]);
        const byte *rr = reply + 14 + len;
        unsigned type = be16(rr), bytes = be16(rr + 4);
        CHECK(be16(rr + 2) == 1 && size == 14 + len + 10 + bytes); // IN, data, TTL
        if (type == 1) {
            CHECK(bytes == 4);
            if (kind == IPV4) CHECK(be32(rr + 10) > 0);
            if (be32(rr + 6) == expected) found |= 1;
        } else {
            CHECK(kind == DUAL_STACK && type == 28 && bytes == 16);
            for (unsigned i = 0; i < 15; ++i) CHECK(rr[6 + i] == 0);
            CHECK(rr[21] == 1);
            found |= 2;
        }
        ++count;
        if (!(flags & 1)) break; // MoreComing
    }
    CHECK(kind == MISSING || found == (kind == DUAL_STACK ? 3u : 1u));
    return cancel(fd, context);
}

static int lookup(int fd, const char *name, const char *ip) {
    unsigned expected = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned octet = 0, digits = 0;
        while (*ip >= '0' && *ip <= '9') {
            CHECK(++digits <= 3);
            octet = octet * 10 + (*ip++ - '0');
        }
        CHECK(digits && octet <= 255 && *ip == (i < 3 ? '.' : 0));
        if (i < 3) ++ip;
        expected = (expected << 8) | octet;
    }
    int error = query(fd, 0x1111111101020304ul, GET_ADDR_INFO, name, IPV4, expected, DEFAULT);
    if (!error) error = query(fd, 0x2222222201020304ul, QUERY_RECORD, name, IPV4, expected, DEFAULT);
    if (!error) CHECK(!submit(fd, cancelled, GET_ADDR_INFO, name, 1, DEFAULT));
    if (!error) error = cancel(fd, cancelled);
    if (!error) error = query(fd, followup, GET_ADDR_INFO, "localhost", IPV4, 0x7f000001, DEFAULT);
    return error;
}

static int blocked_mode(const char *arg) {
    static const char flag[] = "--blocked";
    for (unsigned i = 0; i < sizeof flag; ++i) if (arg[i] != flag[i]) return 0;
    return 1;
}

int main(int argc, char **argv) {
    CHECK(argc == 1 || argc == 3);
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
    int result;
    if (argc == 1) {
        result = query(fd, 1, GET_ADDR_INFO, "localhost", DUAL_STACK, 0x7f000001, DEFAULT);
        if (!result) result = query(fd, 2, GET_ADDR_INFO, "missing.invalid", MISSING, 0, DEFAULT);
        if (result) return result;
        CHECK(submit(fd, 3, GET_ADDR_INFO, "localhost", 1, BAD_FLAGS) == UNSUPPORTED);
        CHECK(submit(fd, 4, QUERY_RECORD, "localhost", 1, UNKNOWN_TAG) == UNSUPPORTED);
        CHECK(submit(fd, 5, GET_ADDR_INFO, "bad..localhost", 1, DEFAULT) == BAD_PARAM);
        CHECK(submit(fd, 6, QUERY_RECORD, "localhost", 1, SHORT_TLV) == BAD_PARAM);
        result = query(fd, 7, QUERY_RECORD, "localhost", IPV4, 0x7f000001, ALLOW_FAILOVER);
    } else if (blocked_mode(argv[1])) {
        result = query(fd, 1, GET_ADDR_INFO, argv[2], MISSING, 0, DEFAULT);
        if (!result) result = query(fd, 2, GET_ADDR_INFO, argv[2], MISSING, 0, LOCAL_ONLY);
    } else result = lookup(fd, argv[1], argv[2]);
    if (result) return result;
    CHECK(!close(fd));
    CHECK(output(1, "dnssd ok\n", 9) == 9);
    return 0;
}
