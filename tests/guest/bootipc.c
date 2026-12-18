#include "calls.h"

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

int main(void) {
    const unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    const unsigned reply = call(-26, 0, 0, 0, 0, 0, 0);
    const unsigned pid = call(20, 0, 0, 0, 0, 0, 0);
    unsigned current = bootstrap(task, reply);
    if (current == ~0u) return 1;
    if (pid > 1) {
        unsigned type = 0;
        if (!current || call(-76, task, current, (word)&type, 0, 0, 0) || type != (1u << 16) ||
            call(39, 0, 0, 0, 0, 0, 0) != 1) return 2;
        unsigned request[32] = {0x1513, 28, current, reply, 0, 780, pid};
        if (call(-31, (word)request, 0x103, 28, sizeof request, reply, 3000) ||
            request[5] != 781 || request[6] != pid + 80) return 3;
        if (call(-18, task, current, 0, 0, 0, 0) || !set_bootstrap(task, reply, 0) ||
            bootstrap(task, reply)) return 4;
        return 37;
    }

    unsigned receive;
    if (current || call(-16, task, 1, (word)&receive, 0, 0, 0) ||
        call(-21, task, receive, receive, 20, 0, 0) || !set_bootstrap(task, reply, receive) ||
        call(-18, task, receive, 0, 0, 0, 0)) return 5;
    char *argv[] = {"boot-ipc-child", 0};
    for (unsigned expected = 2; expected < 4; ++expected) {
        unsigned child = 0, status;
        if (call(244, (word)&child, (word)"/sbin/boot-ipc-child", 0, (word)argv, 0, 0) ||
            child != expected) return 6;
        unsigned request[32] = {0};
        if (call(-31, (word)request, 0x102, 0, sizeof request, receive, 3000) ||
            request[2] == 0 || request[3] != receive || request[5] != 780 || request[6] != child) return 7;
        unsigned response[] = {18, 28, request[2], 0, 0, 781, child + 80};
        if (call(-31, (word)response, 1, 28, 0, 0, 0) ||
            !call(-31, (word)response, 1, 28, 0, 0, 0)) return 8;
        if (call(7, child, (word)&status, 0, 0, 0, 0) != child ||
            status != (37 << 8) || call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 9;
    }
    if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 10;
    return output(1, "boot IPC OK\n", 12) == 12 ? 0 : 11;
}
