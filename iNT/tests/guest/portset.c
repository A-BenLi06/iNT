#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 bits, size, remote, local, voucher, id, payload;
    u32 trailer_type, trailer_size;
} Message;
enum {
    receive_right = 1, set_right = 3, set_type = 1 << 19, make_send = 20,
    move = -20, insert = -22, extract = -23,
    already_in_set = 11, not_in_set = 12, invalid_name = 15, invalid_right = 17,
    invalid_receiver = 0x10004002, timed_out = 0x10004003
};
static u32 task;

static u32 allocate(u32 right) {
    u32 name = 0;
    return call(-16, task, right, (word)&name, 0, 0, 0) ? 0 : name;
}

static long member(long op, u32 port, u32 set) {
    return call(op, task, port, set, 0, 0, 0);
}

static long send(u32 port, u32 value) {
    Message m = {.bits = make_send, .size = 28, .remote = port, .id = 100, .payload = value};
    return call(-31, (word)&m, 1, m.size, 0, 0, 0);
}

static long poll(u32 name, Message *m) {
    return call(-31, (word)m, 2 | 0x100, 0, sizeof *m, name, 0);
}

static int received(u32 name, u32 port, u32 value) {
    Message m;
    return !poll(name, &m) && m.size == 28 && m.id == 100 && !m.remote &&
           m.local == port && m.payload == value;
}

int main(void) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    u32 p = allocate(receive_right), q = allocate(receive_right);
    u32 a = allocate(set_right), b = allocate(set_right), c = allocate(set_right), type;
    if (!task || !p || !q || !a || !b || !c) return 1;
    if (call(-76, task, a, (word)&type, 0, 0, 0) || type != set_type) return 2;
    if (member(insert, p, q) != invalid_right || member(insert, a, b) != invalid_right) return 3;
    if (member(insert, p, a) || member(insert, p, b) || member(insert, q, b)) return 4;
    if (member(insert, p, b) != already_in_set) return 5;

    // A message is consumed once, regardless of how many sets see the port.
    Message m;
    if (send(p, 1) || !received(a, p, 1) || poll(b, &m) != timed_out) return 6;
    if (send(q, 2) || !received(b, q, 2) || send(p, 3) || !received(b, p, 3)) return 7;
    if (member(extract, p, b) || member(extract, p, b) != not_in_set) return 8;
    if (send(p, 4) || poll(b, &m) != timed_out || !received(a, p, 4)) return 9;

    // Move replaces every membership. The queued data stays with its port.
    if (member(insert, p, b) || send(p, 5) || member(move, p, c)) return 10;
    if (poll(a, &m) != timed_out || poll(b, &m) != timed_out || !received(c, p, 5)) return 11;
    if (member(move, p, 0) || member(move, p, 0) != not_in_set) return 12;
    if (send(p, 6) || poll(c, &m) != timed_out || !received(p, p, 6)) return 13;

    // Removing a member leaves the set usable. Removing a set preserves its members.
    if (member(insert, p, b) || send(q, 7) || call(-19, task, q, receive_right, -1, 0, 0)) return 14;
    if (member(insert, q, a) != invalid_name || poll(b, &m) != timed_out) return 15;
    if (send(p, 8) || !received(b, p, 8)) return 16;
    if (send(p, 9) || call(-19, task, b, set_right, -1, 0, 0)) return 17;
    if (call(-76, task, b, (word)&type, 0, 0, 0) != invalid_name ||
        poll(b, &m) != invalid_receiver || !received(p, p, 9)) return 18;
    if (member(move, p, 0) != not_in_set) return 19;
    return 0;
}
