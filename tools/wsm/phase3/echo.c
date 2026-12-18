// SPDX-License-Identifier: GPL-3.0-only
#include "calls.h"

enum { Allocate = 1, Publish, Lookup, Send, Receive };
static unsigned rpc(unsigned op, unsigned port, unsigned *msg) {
    return call(-20001, op, port, (word)msg, 0, 0, 0);
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    long local = call(-28, 0, 0, 0, 0, 0, 0);
    unsigned inbox = rpc(Allocate, 0, 0), msg[9];
    if (!local || !inbox || inbox == ~0u) return 2;
    if (argv[1][0] == 's') {
        if (rpc(Publish, inbox, 0)) return 3;
        if (rpc(Receive, inbox, msg)) return 4;
        if (msg[0] != 0x1112 || msg[3] != inbox || msg[5] != 77 || msg[8] != 8) return 5;
        unsigned reply[] = {18, 28, msg[2], 0, 0, 78, msg[6] + 1};
        if (rpc(Send, 0, reply)) return 6;
        if (rpc(Send, 0, reply) != 0x10000003) return 7;
    } else {
        unsigned dest = rpc(Lookup, 0, 0);
        if (!dest) return 8;
        unsigned request[] = {0x1513, 28, dest, inbox, 0, 77, 1234};
        if (rpc(Send, 0, request)) return 9;
        if (rpc(Receive, inbox, msg)) return 10;
        if (msg[3] != inbox || msg[5] != 78 || msg[6] != 1235 || msg[8] != 8) return 11;
    }
    if (call(-28, 0, 0, 0, 0, 0, 0) != local) return 12;
    return argv[1][0] == 's' ? 77 : 78;
}
