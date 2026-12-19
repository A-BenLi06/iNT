#include "calls.h"

enum { receive_audit = 3u << 24 }; // MACH_RCV_TRAILER_AUDIT

static int boot_sender(const unsigned *message, unsigned pid) {
    if (message[1] != 28) return 0;
    const unsigned *trailer = message + 7;
    const unsigned *audit = trailer + 5;
    unsigned uid = pid == 3 ? 503 : 0, gid = pid == 3 ? 504 : 0;
    return trailer[0] == 0 && trailer[1] == 52 && trailer[3] == uid && trailer[4] == gid &&
           audit[1] == uid && audit[2] == gid && audit[3] == uid &&
           audit[4] == (pid == 3 ? 505 : 0) && audit[5] == pid;
}

static int same(const char *left, const char *right) {
    while (*left && *left == *right) { ++left; ++right; }
    return *left == *right;
}

static unsigned bootstrap(unsigned task, unsigned reply) {
    unsigned m[32] = {0x1513, 36, task, reply, 0, 3409, 0, 1, 4};
    if (call(-31, (word)m, 3, 36, sizeof m, reply, 0) ||
        m[5] != 3509 || m[6] != 1 || m[9] != (17u << 16)) return ~0u;
    return m[7];
}

static int set_bootstrap(unsigned task, unsigned reply, unsigned port) {
    unsigned m[32] = {0x80001513, 52, task, reply, 0, 3410, 1, port, 0, 19u << 16, 0, 1, 4};
    return !call(-31, (word)m, 3, 52, sizeof m, reply, 0) && m[5] == 3510 && !m[8];
}

static int set_registered(unsigned task, unsigned reply, unsigned port) {
    unsigned m[32] = {0x80001513, 64, task, reply, 0, 3403, 3,
                      port, 0, 19u << 16, 0, 0, 19u << 16, 0, 0, 19u << 16};
    return !call(-31, (word)m, 3, 64, sizeof m, reply, 0) && m[5] == 3503 && !m[8];
}

static unsigned registered(unsigned task, unsigned reply) {
    unsigned m[32] = {0x1513, 24, task, reply, 0, 3404};
    if (call(-31, (word)m, 3, 24, sizeof m, reply, 0) || m[5] != 3504 ||
        m[1] != 64 || m[6] != 3 || m[9] != (17u << 16) || m[10] || m[13]) return ~0u;
    return m[7];
}

int main(int argc, char **args, char **env) {
    const unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    const unsigned reply = call(-26, 0, 0, 0, 0, 0, 0);
    const unsigned pid = call(20, 0, 0, 0, 0, 0, 0);
    unsigned current = bootstrap(task, reply);
    if (current == ~0u) return 1;
    word key = (word)"/boot-ipc";
    long fd = call(266, key, pid == 1 ? 0xa02 : 0, 0644, 0, 0, 0);
    if (fd < 0 || (pid == 1 && call(201, fd, 4, 0, 0, 0, 0))) return 28;
    long view = call(197, 0, 16384, pid == 1 ? 3 : 1, 1, fd, 0);
    if (view <= 0 || call(6, fd, 0, 0, 0, 0, 0)) return 30;
    volatile unsigned *shared = (volatile unsigned*)view;
    if (pid > 1 && *shared != pid) return 31;
    if (pid > 1) {
        if (call(336, 8, pid, 1, 2, 0, 0) != -22 ||
            call(336, 8, pid, 1, 23, 0, 0) != -22 ||
            call(336, 8, pid, 1, 15, 0, 0) ||
            call(336, 8, pid, 3, 0, 0, 0) != 11 ||
            call(336, 8, pid, 4, 8, 0, 0) ||
            call(336, 8, pid, 2, 1, 0, 0) ||
            call(336, 8, pid, 2, 1, 0, 0) != -37) return 33;
        if (pid == 3) {
            unsigned groups[] = {504, 506};
            if (call(181, 505, 0, 0, 0, 0, 0) ||
                call(243, 2, (word)groups, 503, 0, 0, 0) ||
                call(23, 503, 0, 0, 0, 0, 0) ||
                call(23, 0, 0, 0, 0, 0, 0) != -1 ||
                call(80, 2, (word)groups, 0, 0, 0, 0) != -1) return 20;
            if (call(266, key, 2, 0, 0, 0, 0) != -13 ||
                call(267, key, 0, 0, 0, 0, 0) != -13) return 29;
        }
        int via_slot = argc == 2 && same(args[1], "registered");
        if (via_slot) {
            if (current) return 12;
            current = registered(task, reply);
        } else if (registered(task, reply)) return 13;
        unsigned type = 0;
        if (!current || call(-76, task, current, (word)&type, 0, 0, 0) || type != (1u << 16) ||
            call(39, 0, 0, 0, 0, 0, 0) != 1) return 2;
        unsigned request[32] = {0x1513, 28, current, reply, 0, 780, pid};
        if (call(-31, (word)request, receive_audit | 0x103, 28, sizeof request, reply, 3000) ||
            request[5] != 781 || request[6] != pid + 80) return 3;
        if (!boot_sender(request, 1)) return 18;
        word base = 0;
        if (call(-10, task, (word)&base, 16384, 3, 0, 0)) return 21;
        unsigned make[32] = {0x80001513,68,task,reply,0,4817,1,0,0,19u<<16,0,1,
                             16384,0,(unsigned)base,(unsigned)(base >> 32),0x400001};
        if (call(-31, (word)make, 3, 68, sizeof make, reply, 0) || make[1] != 56) return 22;
        unsigned send[32] = {0x80001513,40,current,reply,0,782,1,make[7],0,19u<<16};
        if (call(-31, (word)send, 0x103, 40, sizeof send, reply, 3000) || send[5] != 783) return 23;
        // Publish only after the parent has mapped the entry.
        *(volatile unsigned*)base = pid;
        if (call(-18, task, current, 0, 0, 0, 0)) return 4;
        if (via_slot) {
            if (!set_registered(task, reply, 0) || registered(task, reply)) return 14;
        } else if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 4;
        return 37;
    }

    int use_registered = env[0] && same(env[0], "BOOT_REGISTERED=1");
    unsigned receive;
    if (current || registered(task, reply)) return 5;
    if (use_registered) {
        // Guarded, strict, immovable receive right. Only the send right crosses tasks.
        unsigned opts[4] = {0xb3, 128, 0, 0};
        if (call(-24, task, (word)opts, 42, (word)&receive, 0, 0) ||
            !set_registered(task, reply, receive)) return 15;
    } else if (call(-16, task, 1, (word)&receive, 0, 0, 0) ||
               call(-21, task, receive, receive, 20, 0, 0) || !set_bootstrap(task, reply, receive)) return 5;
    if (call(-18, task, receive, 0, 0, 0, 0)) return 5;
    char *argv[] = {"boot-ipc-child", use_registered ? "registered" : 0, 0};
    for (unsigned expected = 2; expected < 4; ++expected) {
        *shared = expected;
        unsigned child = 0, status;
        if (call(244, (word)&child, (word)"/sbin/boot-ipc-child", 0, (word)argv, 0, 0) ||
            child != expected) return 6;
        unsigned request[32] = {0};
        if (call(-31, (word)request, receive_audit | 0x102, 0, sizeof request, receive, 3000) ||
            request[2] == 0 || request[3] != receive || request[5] != 780 || request[6] != child) return 7;
        if (!boot_sender(request, child)) return 19;
        if (call(336, 8, child, 3, 0, 0, 0) != 7) return 34;
        unsigned response[] = {18, 28, request[2], 0, 0, 781, child + 80};
        if (call(-31, (word)response, 1, 28, 0, 0, 0) ||
            !call(-31, (word)response, 1, 28, 0, 0, 0)) return 8;
        if (call(-31, (word)request, 0x102, 0, sizeof request, receive, 3000) ||
            request[5] != 782 || request[1] != 40) return 24;
        unsigned map[32] = {0x80001513,100,task,reply,0,4811,1,request[7],0,19u<<16,0,1,
                            0,0,16384,0,0,0,1,0,0,0,1,1,1};
        if (call(-31, (word)map, 3, 100, sizeof map, reply, 0) || map[1] != 44 || map[8]) return 25;
        word alias = map[9] | ((word)map[10] << 32);
        unsigned ready[] = {18,24,request[2],0,0,783};
        if (*(volatile unsigned*)alias || call(-31, (word)ready, 1, 24, 0, 0, 0)) return 26;
        if (call(7, child, (word)&status, 0, 0, 0, 0) != child ||
            status != (37 << 8) || call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 9;
        if (*(volatile unsigned*)alias != child) return 27;
    }
    if (call(267, key, 0, 0, 0, 0, 0) || call(266, key, 0, 0, 0, 0, 0) != -2 || *shared != 3)
        return 32;
    if (use_registered) {
        if (!set_registered(task, reply, 0) || registered(task, reply) || bootstrap(task, reply) ||
            call(-42, task, receive, 42, 0, 0, 0)) return 16;
        return output(1, "registered IPC OK\n", 18) == 18 ? 0 : 17;
    }
    if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 10;
    return output(1, "boot IPC OK\n", 12) == 12 ? 0 : 11;
}
