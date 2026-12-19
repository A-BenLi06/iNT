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
    UNSUPPORTED = -65544, BAD_PARAM = -65540, RESOLVE = 7, QUERY_RECORD = 8, GET_ADDR_INFO = 15
};
enum answer_kind { DUAL_STACK, MISSING, IPV4 };
enum option { DEFAULT, LOCAL_ONLY, BAD_FLAGS, UNKNOWN_TAG, SHORT_TLV, ALLOW_FAILOVER, INCLUDE_AWDL };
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

static int send_status(int fd, byte *packet, unsigned pos) {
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
    if (option == INCLUDE_AWDL) {
        body[2] |= 0x10;
        body[8] = 1;
    }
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
    return send_status(fd, packet, pos);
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

static int matches(const char *a, const char *b) {
    while (*a == *b) {
        if (!*a) return 1;
        ++a;
        ++b;
    }
    return 0;
}

static int browse_submit(int fd, word context, const char *domain) {
    byte packet[HEADER + 80] = {[3] = 1, [15] = 6, [HEADER + 1] = 0x40,
                               [HEADER + 2] = 0x10, [HEADER + 3] = 0x40};
    __builtin_memcpy(packet + 16, &context, 8);
    static const char service[] = "_int_probe._tcp";
    unsigned body = 9 + sizeof service;
    __builtin_memcpy(packet + HEADER + 9, service, sizeof service);
    for (unsigned i = 0;; ++i) {
        CHECK(body < sizeof packet - HEADER);
        packet[HEADER + body++] = domain[i];
        if (!domain[i]) break;
    }
    return send_status(fd, packet, body);
}

static int browse_event(int fd, word context, unsigned expected) {
    byte hdr[HEADER], body[96];
    CHECK(receive(fd, hdr, sizeof hdr));
    CHECK(be32(hdr) == 1 && be32(hdr + 12) == 66);
    word actual;
    __builtin_memcpy(&actual, hdr + 16, 8);
    CHECK(actual == context && be32(hdr + 4) <= sizeof body);
    unsigned len = be32(hdr + 4);
    CHECK(len >= 15 && receive(fd, body, len));
    CHECK(be32(body) == expected && be32(body + 4) == 1 && !be32(body + 8));
    const char reply[] = "iNT Loopback Probe\0_int_probe._tcp.\0local.";
    CHECK(len == 12 + sizeof reply);
    for (unsigned i = 0; i < sizeof reply; ++i) CHECK(body[12 + i] == reply[i]);
    return 0;
}

static int txt_submit(int fd, word context, const char *owner) {
    byte packet[HEADER + 96] = {[3] = 1, [15] = 8, [HEADER + 1] = 0x40,
                              [HEADER + 2] = 0x10, [HEADER + 3] = 0x40,
                              [HEADER + 8] = 1}; // lo0
    __builtin_memcpy(packet + 16, &context, 8);
    unsigned body = 9;
    for (unsigned i = 0;; ++i) {
        CHECK(body < sizeof packet - HEADER - 4);
        packet[HEADER + body++] = owner[i];
        if (!owner[i]) break;
    }
    packet[HEADER + body++] = 0;
    packet[HEADER + body++] = 16;
    packet[HEADER + body++] = 0;
    packet[HEADER + body++] = 1;
    return send_status(fd, packet, body);
}

static const byte fixture_txt[] = {14, 'M', 'o', 'd', 'e', 'l', '=', 'T', 'e', 's', 't', 'N', 'o', 'd', 'e',
                                   7, 'B', 'l', 'o', 'b', '=', 0, 255};

static int txt_event(int fd, word context, const char *owner) {
    byte hdr[HEADER], body[136];
    CHECK(receive(fd, hdr, sizeof hdr));
    CHECK(be32(hdr) == 1 && be32(hdr + 12) == 68);
    word actual;
    __builtin_memcpy(&actual, hdr + 16, 8);
    unsigned len = be32(hdr + 4);
    CHECK(actual == context && len >= 22 && len <= sizeof body && receive(fd, body, len));
    CHECK(be32(body) == 2 && be32(body + 4) == 1 && !be32(body + 8));
    unsigned off = 12;
    for (unsigned i = 0;; ++i) {
        CHECK(off < len && body[off++] == owner[i]);
        if (!owner[i]) break;
    }
    CHECK(len == off + 10 + sizeof fixture_txt);
    CHECK(be16(body + off) == 16 && be16(body + off + 2) == 1 && be16(body + off + 4) == sizeof fixture_txt);
    for (unsigned i = 0; i < sizeof fixture_txt; ++i) CHECK(fixture_txt[i] == body[off + 6 + i]);
    CHECK(be32(body + off + 6 + sizeof fixture_txt) > 0);
    return 0;
}

static int browse(int fd, int enabled) {
    word context = 0x1111111101020304ul;
    CHECK(browse_submit(fd, context, "example.org.") == UNSUPPORTED);
    if (!enabled) {
        CHECK(browse_submit(fd, context, "") == UNSUPPORTED);
        return 0;
    }
    const char owner[] = "iNT\\032Loopback\\032Probe._int_probe._tcp.local.";
    word metadata = 0x2222222201020304ul;
    CHECK(txt_submit(fd, metadata, owner) == NO_RECORD);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(!browse_submit(fd, context, ""));
        CHECK(browse_submit(fd, context, "local.") == -65547);
        int result = browse_event(fd, context, 2);
        if (result) return result;
        CHECK(txt_submit(fd, metadata, "unknown._int_probe._tcp.local.") == NO_RECORD);
        CHECK(!txt_submit(fd, metadata, owner));
        CHECK(txt_submit(fd, metadata, owner) == -65547);
        result = txt_event(fd, metadata, owner);
        if (result) return result;
        CHECK(!cancel(fd, metadata));
        result = browse_event(fd, context, 0);
        if (result) return result;
        CHECK(!cancel(fd, context));
    }
    return query(fd, followup, GET_ADDR_INFO, "localhost", IPV4, 0x7f000001, DEFAULT);
}

static int resolve_submit(int fd, word context, const char *domain) {
    byte packet[HEADER + 80] = {[3] = 1, [15] = RESOLVE, [HEADER + 8] = 1};
    __builtin_memcpy(packet + 16, &context, 8);
    static const char labels[] = "iNT Loopback Probe\0_int_probe._tcp.";
    unsigned body = 9 + sizeof labels;
    __builtin_memcpy(packet + HEADER + 9, labels, sizeof labels);
    for (unsigned i = 0;; ++i) {
        CHECK(body < sizeof packet - HEADER);
        packet[HEADER + body++] = domain[i];
        if (!domain[i]) break;
    }
    return send_status(fd, packet, body);
}

static int resolve_service(int fd, const char *expected) {
    CHECK(resolve_submit(fd, followup, "example.org.") == UNSUPPORTED);
    if (matches(expected, "disabled")) {
        CHECK(resolve_submit(fd, followup, "local.") == UNSUPPORTED);
        CHECK(submit(fd, followup, GET_ADDR_INFO, "localhost.", 0, INCLUDE_AWDL) == UNSUPPORTED);
        return 0;
    }
    CHECK(!resolve_submit(fd, cancelled, "local."));
    CHECK(resolve_submit(fd, cancelled, "local.") == -65547);
    CHECK(!cancel(fd, cancelled));
    CHECK(!resolve_submit(fd, followup, "local."));
    byte hdr[HEADER], body[136];
    CHECK(receive(fd, hdr, sizeof hdr));
    word context;
    __builtin_memcpy(&context, hdr + 16, 8);
    CHECK(be32(hdr) == 1 && be32(hdr + 12) == 67 && context == followup);
    unsigned n = be32(hdr + 4);
    CHECK(n >= 18 && n <= sizeof body && receive(fd, body, n));
    CHECK(be32(body) == 0 && be32(body + 4) == 1);
    const char owner[] = "iNT\\032Loopback\\032Probe._int_probe._tcp.local.";
    CHECK(n >= 17 + sizeof owner);
    for (unsigned i = 0; i < sizeof owner; ++i) CHECK(body[12+i] == owner[i]);
    const byte *target = body + 12 + sizeof owner;
    if (matches(expected, "missing") || matches(expected, "outside")) {
        CHECK((int)be32(body + 8) == (expected[0] == 'm' ? NO_RECORD : UNSUPPORTED));
        CHECK(n == 17 + sizeof owner && !target[0] && !be16(target + 1) && !be16(target + 3));
        return 0;
    }
    unsigned port = 0;
    for (const char *c = expected; *c; ++c) {
        CHECK(*c >= '0' && *c <= '9');
        port = port * 10 + *c - '0';
    }
    const char host[] = "localhost.";
    CHECK(!be32(body + 8) && n == 16 + sizeof owner + sizeof host + sizeof fixture_txt);
    for (unsigned i = 0; i < sizeof host; ++i) CHECK(target[i] == host[i]);
    const byte *tail = target + sizeof host;
    CHECK(be16(tail) == port && be16(tail + 2) == sizeof fixture_txt);
    for (unsigned i = 0; i < sizeof fixture_txt; ++i) CHECK(tail[4+i] == fixture_txt[i]);
    CHECK(submit(fd, followup, GET_ADDR_INFO, "outside.example", 0, INCLUDE_AWDL) == UNSUPPORTED);
    return query(fd, 1, GET_ADDR_INFO, host, DUAL_STACK, 0x7f000001, INCLUDE_AWDL);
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
    } else if (matches(argv[1], "--browse")) {
        result = browse(fd, argv[2][0] == '1');
    } else if (matches(argv[1], "--resolve")) {
        result = resolve_service(fd, argv[2]);
    } else if (matches(argv[1], "--blocked")) {
        result = query(fd, 1, GET_ADDR_INFO, argv[2], MISSING, 0, DEFAULT);
        if (!result) result = query(fd, 2, GET_ADDR_INFO, argv[2], MISSING, 0, LOCAL_ONLY);
    } else result = lookup(fd, argv[1], argv[2]);
    if (result) return result;
    CHECK(!close(fd));
    CHECK(output(1, "dnssd ok\n", 9) == 9);
    return 0;
}
