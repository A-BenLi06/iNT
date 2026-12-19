#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 bits, size, dest, reply, voucher, id, payload;
    u32 trailer_type, trailer_size;
} Message;

typedef struct {
    word data, receive;
    u32 sent, capacity;
} Vector;

static int vectors(u32 task, u32 port) {
    const word vector = 1ul << 32;
    Message in = {0, 0, 0, 0, 0, 0, 456}, out;
    u32 aux[3] = {99, 99, 77}, copied[3];
    Vector pair[2] = {{(word)&in, (word)&out, 28, sizeof out},
                      {(word)aux, (word)copied, sizeof aux, sizeof copied}};
    word bits = (2ul << 32) | (21 << 8) | 20;
    word ports = ((word)port << 32) | port;
    pair[1].sent = 7;
    if (call8(-47, (word)pair, vector | 1, bits, ports, 0, 0, 0, 0) != 0x10000018) return 30;
    pair[1].sent = 1025;
    if (call8(-47, (word)pair, vector | 1, bits, ports, 0, 0, 0, 0) != 0x10000019) return 31;
    pair[1].sent = sizeof aux;
    pair[1].data = 1;
    if (call8(-47, (word)pair, vector | 1, bits, ports, 0, 0, 0, 0) != 0x10000002) return 32;
    pair[1].data = (word)aux;
    if (call8(-47, (word)pair, vector | 1, bits, ports, 103ul << 32, 0, 0, 0)) return 33;
    pair[1].capacity = 7;
    if (call8(-47, (word)pair, vector | 6, 0, 0, 0, (word)port << 32, 2, 0) != 0x10004013) return 34;
    pair[1].capacity = 8;
    if (call8(-47, (word)pair, vector | 6, 0, 0, 0, (word)port << 32, 2, 0) != 0x10004004 ||
        copied[0] != sizeof aux || out.size != 28) return 35;
    pair[1].capacity = sizeof copied;
    if (call8(-47, (word)pair, vector | 6, 0, 0, 0, (word)port << 32, 2, 0)) return 36;
    if (copied[0] != sizeof aux || copied[1] || copied[2] != 77 || out.payload != 456 ||
        out.id != 103 || out.reply != port || !out.dest || out.dest == port) return 37;
    u32 type, once = out.dest;
    if (call(-76, task, once, (word)&type, 0, 0, 0) || type != 0x40000) return 38;
    if (call8(-47, (word)pair, vector | 3, vector | 18, once, 104ul << 32,
              (word)port << 32, 2, 0) || out.id != 104 || copied[0] || copied[1]) return 39;
    if (call8(-47, (word)pair, vector | 1, vector | 18, once, 0, 0, 0, 0) != 0x1000000a) return 40;
    return 0;
}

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
    int err = vectors(task, port);
    if (err) return err;
    // A zero-limit reply port rejects ordinary sends but accepts the
    // one-shot response to a request, including asynchronous XPC.
    word zeroLimit[] = {0x12, 0};
    u32 reply = 0;
    if (call(-24, task, (word)zeroLimit, 0, (word)&reply, 0, 0)) return 41;
    m = (Message){19, 28, reply, 0, 0, 105, 123};
    if (send(&m) != 0x10000004) return 42;
    m = (Message){20 | (21 << 8), 28, port, reply, 0, 106, 456};
    if (send(&m) || receive(&m, port, sizeof m) || !m.dest) return 43;
    m = (Message){18, 28, m.dest, 0, 0, 107, 789};
    if (send(&m) || receive(&m, reply, sizeof m) || m.id != 107 || m.payload != 789) return 44;
    if (call(-25, task, reply, -1, 0, 0, 0)) return 45;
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
