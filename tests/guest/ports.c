#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 bits, size, dest, reply, voucher, id, payload;
    u32 trailer_type, trailer_size;
} Message;

static long send(Message *m) {
    return call(-31, (word)m, 1, 28, 0, 0, 0);
}

static long receive(Message *m, u32 port, u32 capacity) {
    return call(-31, (word)m, 2 | 4 | 0x100, 0, capacity, port, 0);
}

int main(void) {
    u32 task = call(-28, 0, 0, 0, 0, 0, 0), port = 0, rights = 0;
    if (!task || call(-16, task, 1, (word)&port, 0, 0, 0) || !port) return 1;
    if (call(-76, task, port, (word)&rights, 0, 0, 0) || rights != 0x20000) return 2;
    Message m = {19, 28, port, 0, 0, 100, 123};
    if (send(&m) != 0x1000000a) return 3;
    if (call(-21, task, port, port, 20, 0, 0)) return 4;
    if (call(-76, task, port, (word)&rights, 0, 0, 0) || rights != 0x30000) return 5;
    if (send(&m)) return 6;
    m.id = 101;
    m.payload = 456;
    m.bits = 17;
    if (send(&m) || send(&m) != 0x1000000a) return 7;
    m.size = 0;
    if (receive(&m, port, 24) != 0x10004004 || m.size != 28) return 8;
    if (receive(&m, port, sizeof m) || m.id != 100 || m.payload != 123) return 9;
    if (m.dest || m.reply != port || m.trailer_type || m.trailer_size != 8) return 10;
    if (receive(&m, port, sizeof m) || m.id != 101 || m.payload != 456) return 11;
    if (receive(&m, port, sizeof m) != 0x10004003) return 12;

    // Scalar mach_msg2 supplies the header via registers, even when the buffer differs.
    if (call8(-47, (word)&m, 3, (28ul << 32) | 20, port, 102ul << 32,
              (word)port << 32, sizeof m, 0)) return 13;
    if (m.id != 102 || m.payload != 456 || m.reply != port) return 14;
    if (call(-19, task, port, 1, -1, 0, 0)) return 15;
    if (receive(&m, port, sizeof m) != 0x10004002) return 16;
    if (call(-16, task, 1, 0, 0, 0, 0) != 1) return 17;
    word options[] = {(1ul << 32) | 0x13, 0};
    if (call(-24, task, (word)options, 123, (word)&port, 0, 0)) return 19;
    m.bits = 19; m.dest = port; m.reply = 0; m.size = 28;
    if (send(&m) || send(&m) != 0x10000004) return 20;
    if (call(-25, task, port, -1, 0, 0, 0) != 4) return 21;
    if (call(-25, task, port, -1, 123, 0, 0)) return 22;
    if (receive(&m, port, sizeof m) != 0x10004002) return 23;
    if (call(0, 4, 1, (word)"ipc ok\n", 7, 0, 0) != 7) return 18;
    return 0;
}
