#include "calls.h"

typedef unsigned u32;
enum { limits = 1, status = 2, dnrequests = 3, extended = 7, get = 3217, set = 3218 };
enum { get_context = 3228, set_context = 3229, guarded = 2, strict_guard = 4 };
static u32 task, port, reply, message[32];

static long attrs(u32 name, u32 flavor, u32 *values, u32 *count) {
    return call(-40, task, name, flavor, (word)values, (word)count, 0);
}
static long rpc(u32 id, u32 name, u32 size) {
    message[0] = 19 | (21 << 8);
    message[1] = size;
    message[2] = task;
    message[3] = reply;
    message[4] = 0;
    message[5] = id;
    message[6] = 0;
    message[7] = 1;
    message[8] = name;
    if (call(-31, (word)message, 3, size, sizeof message, reply, 0) ||
        message[5] != id + 100 || message[1] < 36) return -1;
    return (int)message[8];
}
static long request(u32 id, u32 flavor, u32 count, u32 value) {
    message[9] = flavor;
    message[10] = count;
    message[11] = value;
    return rpc(id, port, id == set && count ? 48 : 44);
}

// The 64-bit context starts at byte 36, with MIG's four-byte alignment.
static long set_value(word value) {
    message[9] = (u32)value;
    message[10] = (u32)(value >> 32);
    long result = rpc(set_context, port, 44);
    return message[1] == 36 ? result : -1;
}
static int has_value(word expected) {
    return !rpc(get_context, port, 36) && message[1] == 44 &&
           (message[9] | ((word)message[10] << 32)) == expected;
}
static long guard(word value, int strict) {
    return call(-41, task, port, value, strict, 0, 0);
}
static long assert_guard(word value) {
    message[9] = 8;
    message[10] = 2;
    message[11] = (u32)value;
    message[12] = (u32)(value >> 32);
    return rpc(3242, port, 52);
}
static long unguard(word value) {
    return call(-42, task, port, value, 0, 0, 0);
}

int main(void) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    reply = call(-26, 0, 0, 0, 0, 0, 0);
    if (!task || !reply || call(-16, task, 1, (word)&port, 0, 0, 0)) return 1;
    u32 count = 1, info[18];
    if (attrs(port, limits, info, &count) || count != 1 || info[0] != 5) return 2;
    if (attrs(port, status, info, &count) != 5 || count != 1 || info[0] != 5) return 3;
    if (attrs(port, limits, info, 0) != 1 || attrs(port, limits, 0, &count) != 1) return 4;
    if (attrs(task, limits, info, &count) != 17 || attrs(0, limits, 0, &count) || count) return 5;
    if (request(set, limits, 1, 1025) != 18 || request(set, limits, 0, 0) != 5 ||
        request(set, limits, 2, 0) != -304) return 6;
    if (request(get, limits, 1, 0) || message[1] != 44 || message[9] != 1 || message[10] != 5) return 7;
    if (request(set, limits, 1, 1) || message[1] != 36) return 8;
    u32 group;
    if (call(-16, task, 3, (word)&group, 0, 0, 0) || call(-22, task, port, group, 0, 0, 0) ||
        call(-21, task, port, port, 20, 0, 0)) return 9;
    u32 msg[8] = {19, 24, port, 0, 0, 222};
    if (call(-31, (word)msg, 1, 24, 0, 0, 0) ||
        call(-31, (word)msg, 1, 24, 0, 0, 0) != 0x10000004) return 10;
    count = 18;
    info[17] = 123;
    if (attrs(port, extended, info, &count) || count != 17 || info[17] != 123 ||
        !info[0] || info[1] || info[2] != 1 || info[3] != 1 || info[4] != 1 ||
        info[5] || info[6] != 1) return 11;
    for (u32 i = 7; i < 17; ++i) if (info[i]) return 12;

    // Increasing a full queue's limit must satisfy an armed SEND_POSSIBLE.
    u32 target, previous;
    if (call(-16, task, 1, (word)&target, 0, 0, 0) ||
        call8(-77, task, port, 66, 1, target, 21, (word)&previous, 0) || previous) return 13;
    if (attrs(port, dnrequests, info, &count) || count != 1 || !info[0]) return 14;
    count = 10;
    if (attrs(target, status, info, &count) || info[5] != 1) return 15;
    if (request(set, limits, 1, 1024) ||
        call(-31, (word)message, 2 | 0x100, 0, sizeof message, target, 0) ||
        message[5] != 66 || message[8] != port) return 16;
    if (call(-31, (word)msg, 2 | 0x100, 0, sizeof msg, group, 0) || msg[5] != 222) return 17;
    if (request(get, status, 17, 0) || message[9] != 10 ||
        message[11] != 1 || message[13] != 1024 || message[14]) return 18;

    word opts[] = {(7ul << 32) | 0xb3, 0};
    if (call(-24, task, (word)opts, 42, (word)&port, 0, 0) ||
        attrs(port, status, info, &count) || count != 10 || info[3] != 7 || info[9] != 0x46) return 19;
    if (!has_value(0) || set_value(9) != 4 || unguard(42)) return 20;

    // XNU mach_port_guard_locked refuses an occupied context. Values share
    // the low 32 bits so that a truncated comparison cannot pass this test.
    const word first = 0xfedcba9876543210ul, second = 0x1234567876543210ul;
    if (call(-16, task, 1, (word)&port, 0, 0, 0) || !has_value(0)) return 21;
    if (rpc(get_context, port, 40) != -304 || rpc(set_context, port, 40) != -304 ||
        rpc(get_context, group, 36) != 17 || rpc(set_context, group, 44) != 17) return 22;
    if (call(-41, task, group, first, 0, 0, 0) != 17 ||
        call(-42, task, 0, first, 0, 0, 0) != 15 || unguard(0) != 4) return 23;
    if (set_value(first) || !has_value(first) || guard(second, 0) != 4 ||
        !has_value(first) || set_value(0)) return 24;

    // A non-strict guard follows updates to the receive right's context.
    if (guard(first, 0) || assert_guard(first) != 4 || !has_value(first) || attrs(port, status, info, &count) ||
        info[9] != guarded) return 25;
    if (set_value(second) || !has_value(second) || unguard(first) != 4 ||
        !has_value(second) || unguard(second) || !has_value(0)) return 26;

    // Strict guards hide their value and reject both writes and incorrect keys.
    if (guard(first, 1) || assert_guard(first) || assert_guard(second) != 4 ||
        !has_value(0) || set_value(second) != 4 ||
        unguard(second) != 4 || !has_value(0)) return 27;
    if (attrs(port, status, info, &count) || info[9] != (guarded | strict_guard)) return 28;
    if (unguard(first) || !has_value(0) || attrs(port, status, info, &count) ||
        info[9] || set_value(second) || !has_value(second)) return 29;
    // MACH_PORT_TEMPOWNER enables importance donation without removing a guard.
    enum { temp_owner = 4, importance_flags = 9 };
    if (set_value(0) || guard(first, 1) || request(set, temp_owner, 0, 0) ||
        !has_value(0) || attrs(port, status, info, &count) ||
        info[9] != (guarded | strict_guard | importance_flags)) return 30;
    if (unguard(first) || attrs(port, status, info, &count) || info[9] != importance_flags ||
        request(get, temp_owner, 1, 0) != 4) return 31;
    port = call(-91, 0, 0, 0, 0, 0, 0);
    if (!port || request(set, temp_owner, 0, 0) != 4) return 32;
    port = call(-50, 0, 0, 0, 0, 0, 0);
    if (!port || request(set, temp_owner, 0, 0) != 4) return 33;
    opts[0] = 4;
    if (call(-24, task, (word)opts, 0, (word)&port, 0, 0) ||
        attrs(port, status, info, &count) || info[9] != importance_flags) return 34;
    return 0;
}
