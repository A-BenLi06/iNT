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
    enum { page = 16384, size = 16 << 20 };
    if (server) {
        if (call(-31, (word)msg, 0x102, 0, sizeof msg, service, 1500)) return 13;
        if (msg[0] != 0x80001112 || msg[5] != 79 || msg[6] != 1 || msg[10] != size) return 14;
        word base = msg[7] | ((word)msg[8] << 32);
        if (!base || (base % page) || call(-14, task, base, page, 0, 5, 0) != 2) return 15;
        volatile unsigned char *data = (void *)base;
        for (unsigned i = 0; i < size; i += page)
            if (data[i] != (unsigned char)(1 + i / page)) return 16;
        data[0] = 42;
        data[16] = 43;
        // Move a partial page. The receiver must not see any bytes past it.
        data[17] = 44;
        unsigned answer[] = {0x80000012, 44, msg[2], 0, 0, 80, 1,
                             (unsigned)base, base >> 32, 0x01000101, 17};
        if (call(-31, (word)answer, 1, sizeof answer, 0, 0, 0)) return 17;
        if (!call(-14, task, base, page, 0, 1, 0) || data[page] != 2 ||
            call(73, base + page, size - page, 0, 0, 0, 0)) return 18;
    } else {
        long base = call(197, 0, size, 3, 0x1002, -1, 0);
        if (base <= 0) return 19;
        volatile unsigned char *data = (void *)base;
        for (unsigned i = 0; i < size; i += page) data[i] = 1 + i / page;
        unsigned packet[32] = {0x80001513, 60, service, reply, 0, 79, 2,
                               (unsigned)base, base >> 32, 0x01000101, 17,
                               0, 0, 0x01010000, 8};
        // The invalid second descriptor must not deallocate the first one.
        if (call(-31, (word)packet, 1, 60, 0, 0, 0) != 0x1000000c || data[0] != 1) return 20;
        packet[1] = 44;
        packet[6] = 1;
        packet[9] = 0x01010000;
        packet[10] = size;
        if (call(-31, (word)packet, 0x103, 44, sizeof packet, reply, 1500)) return 21;
        if (packet[5] != 80 || packet[6] != 1 || packet[10] != 17 || data[0] != 1) return 22;
        word answer = packet[7] | ((word)packet[8] << 32);
        if (!answer || (answer % page)) return 23;
        volatile unsigned char *view = (void *)answer;
        if (view[0] != 42 || view[16] != 43 || view[17]) return 24;
        if (call(73, base, size, 0, 0, 0, 0) || call(73, answer, page, 0, 0, 0, 0)) return 25;
    }
    return server ? 77 : 78;
}
