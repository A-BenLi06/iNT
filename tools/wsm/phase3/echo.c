// SPDX-License-Identifier: GPL-3.0-only
#include "calls.h"

enum { Allocate = 1, Publish, Lookup };
static unsigned control(unsigned op, unsigned port) {
    return call(-20001, op, port, 0, 0, 0, 0);
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    long local = call(-28, 0, 0, 0, 0, 0, 0);
    unsigned inbox = control(Allocate, 0), msg[9] = {0};
    if (!local || !inbox || control(4, 0) != 4) return 2;

    // Local loopback after joining the session must still use the local queue.
    unsigned private = call(-26, 0, 0, 0, 0, 0, 0);
    if (!private || private == inbox || control(Publish, private) != 4) return 13;
    unsigned loop[9] = {20, 28, private, 0, 0, 22, 9876};
    if (call(-31, (word)loop, 0x103, 28, sizeof loop, private, 0) ||
        loop[3] != private || loop[6] != 9876) return 14;
    if (call(-31, (word)msg, 0x102, 0, sizeof msg, inbox, 0) != 0x10004003) return 15;

    if (argv[1][0] == 's') {
        if (control(Publish, inbox)) return 3;
        if (call(-31, (word)msg, 0x102, 0, sizeof msg, inbox, 5000)) return 4;
        if (msg[0] != 0x1112 || msg[3] != inbox || msg[5] != 77 || msg[8] != 8) return 5;
        unsigned reply[] = {18, 28, msg[2], 0, 0, 78, msg[6] + 1};
        if (call(-31, (word)reply, 1, 28, 0, 0, 0)) return 6;
        // Consuming the alias leaves no local MOVE_SEND_ONCE right.
        if (call(-31, (word)reply, 1, 28, 0, 0, 0) != 0x1000000a) return 7;
    } else {
        unsigned dest = control(Lookup, 0);
        if (!dest) return 8;
        unsigned invalid[] = {0x1513, 28, dest, private, 0, 77, 666};
        if (call(-31, (word)invalid, 1, 28, 0, 0, 0) != 0x1000000a) return 9;
        // Combined mach_msg2 reads its header from registers.
        msg[6] = 1234;
        if (call8(-47, (word)msg, 0x103, (28ul << 32) | 0x1513,
                  ((word)inbox << 32) | dest, 77ul << 32,
                  (word)inbox << 32, sizeof msg, 5000)) return 10;
        if (msg[3] != inbox || msg[5] != 78 || msg[6] != 1235 || msg[8] != 8) return 11;
    }
    if (call(-28, 0, 0, 0, 0, 0, 0) != local) return 12;
    return argv[1][0] == 's' ? 77 : 78;
}
