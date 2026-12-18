// SPDX-License-Identifier: GPL-3.0-only
#include "calls.h"

// Match tests/trust_ports.cpp's launchd dictionaries using ioswine xpcwire.
static unsigned find_service(unsigned boot, unsigned reply, int server) {
    struct Packet {
        unsigned bits, size, dest, reply, voucher, id;
        unsigned magic, version, dictionary, bytes, fields;
        char name[8];
        unsigned string, length;
        char service[16];
        struct Entry { char key[8]; unsigned type, low, high; } options[3];
    };
    union { struct Packet p; unsigned msg[160]; } buffer;
    struct Packet p = {
        0x1513, 0, boot, reply, 0, server ? 0x40000325 : 0x40000324,
        0x40585043, 5, 0xf000, 0, server ? 4u : 1u, "name", 0x9000, 14,
        "org.iuwp.echo", {{"type", 0x4000, 6, 0}, {"handle", 0x4000, 0, 0}, {"flags", 0x4000, 0, 0}}
    };
    p.size = server ? sizeof p : __builtin_offsetof(struct Packet, options);
    p.bytes = p.size - 40;
    buffer.p = p;
    if (call(-31, (word)&buffer, 3, p.size, sizeof buffer, reply, 0)) return 0;
    unsigned *msg = buffer.msg;
    return msg[6] == 1 && msg[9] == ((server ? 16u : 17u) << 16) ? msg[7] : 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    int server = argv[1][0] == 's';
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    unsigned reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned bootstrap[32] = {0x1513, 36, task, reply, 0, 3409, 0, 1, 4};
    if (call(-31, (word)bootstrap, 3, 36, sizeof bootstrap, reply, 0)) return 2;
    unsigned service = 0;
    for (int i = 0; i < (server ? 1 : 1000) && !service; i++)
        service = find_service(bootstrap[7], reply, server);
    if (!service) return 3;
    unsigned type;
    if (call(-76, task, service, (word)&type, 0, 0, 0) ||
        type != (server ? 0x20000 : 0x10000)) return 4;

    // Private loopback after check-in must never reach the session.
    unsigned loop[9] = {20, 28, reply, 0, 0, 22, 9876};
    if (call(-31, (word)loop, 0x103, 28, sizeof loop, reply, 0) ||
        loop[3] != reply || loop[6] != 9876) return 5;

    unsigned msg[32] = {0};
    if (server) {
        if (call(-31, (word)msg, 0x03000102, 0, sizeof msg, service, 1500)) return 6;
        if (msg[0] != 0x1112 || msg[3] != service || msg[5] != 77 ||
            msg[8] != 52 || msg[17] < 100) return 7;
        unsigned response[] = {18, 32, msg[2], 0, 0, 78, msg[6] + 1, 5678};
        if (call(-31, (word)response, 1, sizeof response, 0, 0, 0)) return 8;
        if (call(-31, (word)response, 1, sizeof response, 0, 0, 0) != 0x1000000a) return 9;
    } else {
        msg[6] = 1234;
        if (call8(-47, (word)msg, 0x103, (28ul << 32) | 0x1513,
                  ((word)reply << 32) | service, 77ul << 32,
                  (word)reply << 32, sizeof msg, 1500)) return 10;
        if (msg[3] != reply || msg[5] != 78 || msg[6] != 1235 || msg[7] != 5678 || msg[9] != 8) return 12;
    }
    return server ? 77 : 78;
}
