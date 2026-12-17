// SPDX-License-Identifier: GPL-3.0-or-later
// Based on iDroid a64df1ce tests/abi/necp.c and tests/guest/network.c.
// The endpoints are NECP policy inputs only. No socket ever connects.
#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
typedef unsigned char byte;
typedef byte uuid[16];
enum {
    close_fd = 6, dup = 41, fcntl = 92, socket = 97, setsockopt = 105,
    getsockopt = 118, poll = 230, workq_open = 367, guarded_close_np = 442, change_fdguard_np = 444,
    absolute_time = -3, mach_msg = -31, timebase_info = -89,
    timer_create = -91, timer_destroy = -92, timer_arm = -93,
    MACH_RCV_MSG = 2, MACH_RCV_TIMEOUT = 0x100,
    necp_open = 501, necp_client_action = 502, GUARD_CLOSE = 1, GUARD_DUP = 2,
    ADD = 1, REMOVE = 2, COPY_PARAMETERS = 3, COPY_RESULT = 4, COPY_INTERFACE = 9,
    COPY_UPDATED = 16, ADD_FLOW = 17, REMOVE_FLOW = 18, COPY_FINAL = 26,
    AF_INET = 2, AF_INET6 = 30, SOCK_STREAM = 1, SOL_SOCKET = 0xffff,
    SO_NECP_CLIENTUUID = 0x1111, F_GETFD = 1, POLLIN = 1, POLLOUT = 4,
    EV_ADD = 1, EV_ENABLE = 4, EV_CLEAR = 32, EV_DISPATCH = 128,
    EPERM = 1, ENOENT = 2, EBADF = 9, EFAULT = 14, EINVAL = 22, ERANGE = 34
};

// XNU bsd/net/necp.h. A type 201 value is a 28-byte necp_client_endpoint
// union, even when its sockaddr_in occupies only the first 16 bytes.
static const byte v4[33] = {201, 28, 0, 0, 0, 16, AF_INET, 0, 80, 127, 0, 0, 1};
static const byte v6[33] = {201, 28, 0, 0, 0, 28, AF_INET6, 0, 80, [5 + 23] = 1};
static const byte remote[33] = {201, 28, 0, 0, 0, 16, AF_INET, 0, 80, 192, 0, 2, 1};
static const byte local_name[33] = {201, 28, 0, 0, 0, 28, 0, 0, 80, 2, 0, 0, 0,
                                   'L','o','c','a','l','h','o','s','t','.'};
static const uuid none;

static long action(int fd, int op, byte *id, const void *buffer, word size) {
    return call(necp_client_action, fd, op, (word)id, id ? sizeof(uuid) : 0, (word)buffer, size);
}

static int readable(int fd) {
    struct { int fd; short events, revents; } p = {fd, POLLIN | POLLOUT, -1};
    long n = call(poll, (word)&p, 1, 0, 0, 0, 0);
    if (n == 0 && !p.revents) return 0;
    return (n == 1 && p.revents == POLLIN) ? 1 : -1;
}

// kevent_id with WORKLOOP | IMMEDIATE drains synchronously, without a worker.
static long read_event(int fd, unsigned short flags) {
    struct event {
        word ident;
        short filter;
        unsigned short flags;
        unsigned qos;
        word udata;
        unsigned fflags, xflags;
        long data;
        word ext[4];
    } change = {.ident = fd, .filter = -1, .flags = flags, .qos = 0x2ff, .udata = 0x1234}, out;
    _Static_assert(sizeof out == 72, "kevent_qos_s");
    long n = call8(375, 0x12340000, (word)&change, !!flags, (word)&out, 1, 0, 0, 0x401);
    if (n == 1 && (out.ident != (word)fd || out.filter != -1 || out.udata != change.udata ||
                   out.flags != (EV_CLEAR | EV_DISPATCH) || out.data || out.fflags)) return -1;
    return n;
}

static int equal(const byte *a, const byte *b, unsigned n) {
    for (unsigned i = 0; i < n; ++i) if (a[i] != b[i]) return 0;
    return 1;
}

static unsigned u32(const byte *p) {
    unsigned value;
    __builtin_memcpy(&value, p, sizeof value);
    return value;
}

// Match the named client and check route consistency without assuming TLV order.
static int result(int fd, int op, byte *query, const uuid expected, int family) {
    byte buf[2048];
    long n = action(fd, op, query, buf, sizeof buf);
    if (n <= 0 || n > (long)sizeof buf) return 0;
    int named = 0, policy = 0, flags = 0, routed = 0, iface = 0, mtu = 0;
    const unsigned index = family < 0 ? 4 : 1;
    for (unsigned at = 0; at < n;) {
        if (n - at < 5) return 0;
        byte type = buf[at];
        unsigned size = u32(buf + at + 1);
        at += 5;
        if (size > n - at) return 0;
        const byte *value = buf + at;
        if (type == 1) named = size == 16 && equal(value, expected, 16);
        if (type == 2) policy = size == 4 && u32(value) == !!family;
        if (type == 10) mtu = size == 4 && u32(value) > 0;
        if (type == 7 && size == 4) {
            unsigned f = u32(value);
            if (family < 0) flags = f == 0x24; // IPv4 uplink
            else flags = family ? (f & 0x21) == 0x21 && (f & (family == AF_INET ? 4 : 8)) : !(f & 0x20);
        }
        if (type == 5) {
            if (size != 4 || u32(value) != index) return 0;
            routed = 1;
        }
        if (type == 8) {
            if (size != 8 || u32(value + 4) != index) return 0;
            iface = 1;
        }
        at += size;
    }
    return named && policy && flags && routed == !!family && iface == !!family && mtu == !!family;
}

static int socket_id(int fd, const uuid expected) {
    uuid out;
    for (unsigned i = 0; i < sizeof out; ++i) out[i] = 0x55;
    unsigned len = sizeof out;
    return !call(getsockopt, fd, SOL_SOCKET, SO_NECP_CLIENTUUID, (word)out, (word)&len, 0) &&
           len == sizeof out && equal(out, expected, sizeof out);
}

int main(int argc, char **argv) {
    int original = call(necp_open, 0, 0, 0, 0, 0, 0);
    CHECK(original >= 3 && readable(original) == 0);
    if (argc == 2) {
        // Consult the host routing table only. A disconnected PC has no route.
        uuid query;
        CHECK(equal((const byte *)argv[1], (const byte *)"route", 6));
        CHECK(!action(original, ADD, query, remote, sizeof remote));
        if (result(original, COPY_RESULT, query, query, -AF_INET)) {
            CHECK(output(1, "route ok\n", 9) == 9);
        } else {
            CHECK(result(original, COPY_RESULT, query, query, 0));
            CHECK(output(1, "route unavailable\n", 18) == 18);
        }
        CHECK(!call(close_fd, original, 0, 0, 0, 0, 0));
        return 0;
    }
    int fd = call(dup, original, 0, 0, 0, 0, 0);
    CHECK(fd >= 3 && fd != original);
    CHECK(call(fcntl, original, F_GETFD, 0, 0, 0, 0) == 3); // CLOEXEC | CLOFORK
    CHECK(call(fcntl, fd, F_GETFD, 0, 0, 0, 0) == 0);

    // Guard state belongs to a descriptor, while NECP clients belong to the open.
    const word key = 0xabadcafe00112233ul, next = 0xbadc0ffe00112233ul;
    const unsigned guards = GUARD_CLOSE | GUARD_DUP;
    int saved = 0;
    CHECK(!call(change_fdguard_np, fd, 0, 0, (word)&key, guards, (word)&saved));
    CHECK(saved == 0 && call(fcntl, fd, F_GETFD, 0, 0, 0, 0) == 3);
    CHECK(call(close_fd, fd, 0, 0, 0, 0, 0) == -EPERM);
    CHECK(call(dup, fd, 0, 0, 0, 0, 0) == -EPERM);
    CHECK(call(change_fdguard_np, fd, (word)&next, guards, 0, 0, 0) == -EPERM);
    int flags = 0;
    CHECK(!call(change_fdguard_np, fd, (word)&key, guards, (word)&next, GUARD_DUP, (word)&flags));
    CHECK(flags == 3 && call(fcntl, fd, F_GETFD, 0, 0, 0, 0) == 1);
    CHECK(call(guarded_close_np, fd, (word)&key, 0, 0, 0, 0) == -EPERM);
    CHECK(!call(change_fdguard_np, fd, (word)&next, GUARD_DUP, 0, 0, (word)&saved));
    CHECK(saved == 1 && call(fcntl, fd, F_GETFD, 0, 0, 0, 0) == 0);

    uuid id, second, wild = {0};
    byte buf[256];
    static const byte oversized[1025] = {250, 0xfc, 3}; // 1020 bytes plus TLV header
    CHECK(action(fd, ADD, id, oversized, sizeof oversized) == -EINVAL);
    CHECK(action(fd, ADD, id, v4, 0) == -EINVAL);
    CHECK(action(fd, ADD, id, 0, sizeof v4) == -EINVAL);
    CHECK(action(fd, ADD, id, (void *)1, sizeof v4) == -EFAULT);
    CHECK(readable(fd) == 0);
    // Workloop polling requires a registered pthread ABI. No worker is started.
    word registration[7] = {sizeof registration};
    CHECK(call(366, (word)main, (word)main, 1024, (word)registration, sizeof registration, 0) > 0);
    CHECK(read_event(fd, EV_ADD | EV_CLEAR | EV_DISPATCH) == 0);
    CHECK(!action(original, ADD, id, v4, sizeof v4));
    CHECK(read_event(fd, 0) == 1);
    CHECK(!equal(id, none, 16) && !(id[9] & 1));
    CHECK(action(fd, COPY_PARAMETERS, id, buf, sizeof buf) == sizeof v4);
    CHECK(equal(buf, v4, sizeof v4));
    CHECK(call(necp_client_action, fd, COPY_PARAMETERS, (word)id, 8, (word)buf, sizeof buf) == -ERANGE);
    CHECK(call(necp_client_action, fd, COPY_RESULT, (word)id, 8, (word)buf, sizeof buf) == -ERANGE);
    CHECK(action(fd, COPY_UPDATED, id, buf, 1) == -EINVAL);
    CHECK(action(fd, COPY_UPDATED, id, (void *)1, sizeof buf) == -EFAULT);
    CHECK(readable(original) == 1 && readable(fd) == 1);

    // Reading one of two clients must leave both descriptors ready for the other.
    CHECK(!action(fd, ADD, second, v6, sizeof v6));
    CHECK(!equal(id, second, 16));
    CHECK(result(original, COPY_RESULT, second, second, AF_INET6));
    CHECK(readable(fd) == 1);
    CHECK(result(fd, COPY_UPDATED, wild, id, AF_INET));
    CHECK(equal(wild, none, 16) && readable(original) == 0);
    CHECK(action(fd, COPY_UPDATED, wild, buf, sizeof buf) == -ENOENT);
    CHECK(action(fd, COPY_UPDATED, id, buf, sizeof buf) == 0);
    CHECK(action(fd, COPY_FINAL, id, buf, sizeof buf) == 0);
    CHECK(!action(fd, REMOVE, second, 0, 0));
    CHECK(action(fd, COPY_RESULT, second, buf, sizeof buf) == -ENOENT);
    CHECK(!call(close_fd, original, 0, 0, 0, 0, 0));
    CHECK(action(original, COPY_RESULT, id, buf, sizeof buf) == -EBADF);
    CHECK(result(fd, COPY_RESULT, id, id, AF_INET));

    CHECK(!action(fd, ADD, second, remote, sizeof remote));
    CHECK(readable(fd) == 1 && read_event(fd, 0) == 0); // still disabled
    CHECK(read_event(fd, EV_ENABLE) == 1);
    CHECK(result(fd, COPY_UPDATED, 0, second, 0)); // no route under --network loopback
    CHECK(!action(fd, REMOVE, second, 0, 0));
    CHECK(!action(fd, ADD, second, local_name, sizeof local_name));
    CHECK(result(fd, COPY_RESULT, second, second, AF_INET));
    CHECK(!action(fd, REMOVE, second, 0, 0));
    __builtin_memcpy(buf, local_name, sizeof local_name);
    buf[23] = 'x'; // localhost.x must not inherit the localhost route
    CHECK(!action(fd, ADD, second, buf, sizeof local_name));
    CHECK(result(fd, COPY_RESULT, second, second, 0));
    CHECK(!action(fd, REMOVE, second, 0, 0));
    CHECK(!action(fd, ADD, second, v4, sizeof v4));
    CHECK(action(fd, COPY_FINAL, second, buf, 1) == -EINVAL);
    CHECK(readable(fd) == 0); // FINAL discards even when the buffer is too small
    CHECK(!action(fd, REMOVE, second, 0, 0));

    unsigned index = 1;
    struct {
        byte name[24];
        unsigned index, generation, type, delegate, flags, mtu;
        byte details[68];
    } iface;
    _Static_assert(sizeof iface == 116, "Darwin necp_interface_details");
    CHECK(call(necp_client_action, fd, COPY_INTERFACE, (word)&index, 4, (word)&iface, sizeof iface - 1) == -EINVAL);
    CHECK(!call(necp_client_action, fd, COPY_INTERFACE, (word)&index, 4, (word)&iface, sizeof iface));
    CHECK(equal(iface.name, (const byte *)"lo0", 4) && iface.index == index && iface.type == 1 && iface.mtu);

    int s = call(socket, AF_INET, SOCK_STREAM, 0, 0, 0, 0);
    CHECK(s >= 3 && socket_id(s, none));
    CHECK(call(setsockopt, s, SOL_SOCKET, SO_NECP_CLIENTUUID, (word)none, 16, 0) == -EINVAL);
    CHECK(call(setsockopt, s, SOL_SOCKET, SO_NECP_CLIENTUUID, (word)second, 16, 0) == -ENOENT);
    CHECK(!call(setsockopt, s, SOL_SOCKET, SO_NECP_CLIENTUUID, (word)id, 16, 0));
    CHECK(socket_id(s, id));
    CHECK(!call(close_fd, s, 0, 0, 0, 0, 0));

    struct { uuid agent, registration; unsigned short flags, count; } flow = {0};
    CHECK(action(fd, ADD_FLOW, id, &flow, sizeof flow - 1) == -EINVAL);
    CHECK(!action(fd, ADD_FLOW, id, &flow, sizeof flow));
    CHECK((flow.registration[9] & 1) && equal(flow.agent, none, 16));
    CHECK(result(fd, COPY_RESULT, flow.registration, id, AF_INET));
    CHECK(!action(fd, REMOVE_FLOW, flow.registration, 0, 0));
    CHECK(action(fd, COPY_RESULT, flow.registration, buf, sizeof buf) == -ENOENT);
    CHECK(!action(fd, REMOVE, id, 0, 0));
    CHECK(!action(fd, ADD, second, v4, sizeof v4) && readable(fd) == 1);
    CHECK(!action(fd, REMOVE, second, 0, 0) && readable(fd) == 0);

    // A drained NECP notification has no polling deadline. Once workqueue
    // scheduling is live, an unrelated Mach timer must still wake the caller.
    CHECK(!action(fd, ADD, second, v4, sizeof v4));
    CHECK(result(fd, COPY_UPDATED, wild, second, AF_INET));
    CHECK(readable(fd) == 0 && read_event(fd, EV_ENABLE) == 0);
    CHECK(!call(workq_open, 0, 0, 0, 0, 0, 0));
    struct {
        unsigned bits, size, remote, local, voucher, id;
        word unused[3];
        unsigned trailer_type, trailer_size;
    } expiration;
    unsigned ratio[2];
    CHECK(!call(timebase_info, (word)ratio, 0, 0, 0, 0, 0) && ratio[0] && ratio[1]);
    long timer = call(timer_create, 0, 0, 0, 0, 0, 0);
    CHECK(timer > 0);
    word deadline = call(absolute_time, 0, 0, 0, 0, 0, 0) + 50000000ul * ratio[1] / ratio[0];
    CHECK(!call(timer_arm, timer, deadline, 0, 0, 0, 0));
    CHECK(!call(mach_msg, (word)&expiration, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof expiration, timer, 1000));
    CHECK(expiration.size == 48 && expiration.local == timer);
    CHECK((word)call(absolute_time, 0, 0, 0, 0, 0, 0) >= deadline);
    CHECK(!call(timer_destroy, timer, 0, 0, 0, 0, 0));
    CHECK(!action(fd, REMOVE, second, 0, 0));

    CHECK(!call(change_fdguard_np, fd, 0, 0, (word)&key, guards, 0));
    CHECK(!call(guarded_close_np, fd, (word)&key, 0, 0, 0, 0));
    CHECK(call(close_fd, fd, 0, 0, 0, 0, 0) == -EBADF);
    CHECK(output(1, "necp ok\n", 8) == 8);
    return 0;
}
