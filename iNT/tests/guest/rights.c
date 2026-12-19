#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 name, pad;
    unsigned short reserved;
    unsigned char disposition, type;
} PortDescriptor;
typedef struct {
    u32 bits, size, remote, local, voucher, id, count;
    PortDescriptor ports[2];
    u32 payload;
} Message;
typedef struct {
    Message message;
    u32 trailer_type, trailer_size;
} Buffer;
_Static_assert(sizeof(PortDescriptor) == 12 && sizeof(Message) == 56, "Mach message layout");

enum {
    move_receive = 16, move_send = 17, copy_send = 19, make_send = 20,
    send_right = 1 << 16, receive_right = 1 << 17, both = send_right | receive_right,
    invalid_right = 0x1000000a, invalid_name = 0x10004002,
    timed_out = 0x10004003, too_large = 0x10004004
};
static const u32 complex_bit = 0x80000000u;
static u32 task;

static u32 allocate(int with_send) {
    u32 name = 0;
    if (call(-16, task, 1, (word)&name, 0, 0, 0)) return 0;
    if (with_send && call(-21, task, name, name, make_send, 0, 0)) return 0;
    return name;
}

static u32 rights(u32 name) {
    u32 result = 0;
    return call(-76, task, name, (word)&result, 0, 0, 0) ? 0 : result;
}

static long send(Message *m) {
    return call(-31, (word)m, 1, m->size, 0, 0, 0);
}

static long receive(u32 port, Buffer *out, u32 capacity) {
    return call(-31, (word)out, 2 | 4 | 0x100, 0, capacity, port, 0);
}

int main(void) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    u32 inbox = allocate(1), moved = allocate(1), made = allocate(0);
    if (!task || !inbox || !moved || !made) return 1;
    Message transfer = {
        .bits = complex_bit | copy_send, .size = sizeof(Message), .remote = inbox,
        .id = 100, .count = 2, .payload = 123,
        .ports = {{.name = moved, .disposition = move_receive},
                  {.name = made, .disposition = copy_send}}
    };
    Buffer out;
    // The second descriptor has no send right to copy. Reject the entire send.
    if (send(&transfer) != invalid_right) return 2;
    if (rights(moved) != both || rights(made) != receive_right ||
        receive(inbox, &out, sizeof out) != timed_out) return 3;

    transfer.ports[1].disposition = make_send;
    if (send(&transfer)) return 4;
    if (rights(moved) != send_right || rights(made) != receive_right) return 5;
    Message ping = {.bits = copy_send, .size = 24, .remote = moved, .id = 101};
    if (send(&ping) || receive(moved, &out, sizeof out) != invalid_name) return 6;
    // MACH_RCV_LARGE must leave both rights in transit until a successful receive.
    if (receive(inbox, &out, 24) != too_large || out.message.size != sizeof(Message) ||
        rights(moved) != send_right || rights(made) != receive_right) return 7;
    if (receive(inbox, &out, sizeof out)) return 8;
    const Message *m = &out.message;
    if (!(m->bits & complex_bit) || m->size != sizeof(Message) || m->remote || m->local != inbox ||
        m->id != 100 || m->count != 2 || m->payload != 123) return 9;
    if (m->ports[0].type || m->ports[0].name != moved || m->ports[0].disposition != move_receive ||
        m->ports[1].type || m->ports[1].name != made || m->ports[1].disposition != move_send) return 10;
    if (rights(moved) != both || rights(made) != both) return 11;
    if (receive(moved, &out, sizeof out) || m->id != 101 || m->local != moved) return 12;

    // MAKE_SEND contributed exactly one user reference when it was delivered.
    ping.bits = move_send;
    ping.remote = made;
    ping.id = 102;
    if (send(&ping) || rights(made) != receive_right || send(&ping) != invalid_right) return 13;
    if (receive(made, &out, sizeof out) || m->id != 102 || m->local != made) return 14;
    // Optional and dead ports are sentinels, not entries in the name table.
    transfer.ports[0].name = 0;
    transfer.ports[1].name = ~0u;
    if (send(&transfer) || receive(inbox, &out, sizeof out)) return 15;
    if (m->ports[0].name || m->ports[0].disposition != move_receive ||
        m->ports[1].name != ~0u || m->ports[1].disposition != move_send) return 16;
    return 0;
}
