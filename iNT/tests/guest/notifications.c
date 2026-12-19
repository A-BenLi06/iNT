#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 bits, size, remote, local, voucher, id;
    union {
        struct { u32 ndr[2], value; } scalar;
        struct {
            u32 count, name, pad;
            unsigned short reserved;
            unsigned char disposition, type;
        } port;
    };
    u32 trailer[2];
} Notification;
_Static_assert(sizeof(Notification) == 48, "Mach notification and minimal trailer");

enum {
    move_receive = 16, move_once = 18, copy_send = 19, make_send = 20, make_once = 21,
    send_possible = 66, port_destroyed = 69, no_senders = 70, send_once = 71, dead_name = 72,
    receive_right = 1 << 17, once_right = 1 << 18, dead_right = 1 << 20,
    invalid_name = 15, timed_out = 0x10004003, too_large = 0x10004004
};
static u32 task, inbox;

static u32 allocate(int with_send) {
    u32 name = 0;
    if (call(-16, task, 1, (word)&name, 0, 0, 0)) return 0;
    if (with_send && call(-21, task, name, name, make_send, 0, 0)) return 0;
    return name;
}

static int subscribe(u32 name, u32 id, u32 sync) {
    u32 previous = ~0u;
    return !call8(-77, task, name, id, sync, inbox, make_once, (word)&previous, 0) && !previous;
}

static long poll(u32 name, Notification *msg) {
    return call(-31, (word)msg, 2 | 0x100, 0, sizeof *msg, name, 0);
}

static int scalar(u32 id, u32 value) {
    Notification msg;
    return !poll(inbox, &msg) && msg.local == inbox && !msg.remote && msg.id == id &&
           msg.size == 36 && !(msg.bits & 0x80000000u) && !msg.scalar.ndr[0] &&
           msg.scalar.ndr[1] == 1 && msg.scalar.value == value;
}

static int check_no_senders(void) {
    u32 port = allocate(1);
    Notification msg;
    // Two user references, but only one MAKE_SEND. The first release cannot fire.
    if (!port || call(-19, task, port, 0, 1, 0, 0) || !subscribe(port, no_senders, 1)) return 2;
    if (call(-18, task, port, 0, 0, 0, 0) || poll(inbox, &msg) != timed_out) return 3;
    if (call(-18, task, port, 0, 0, 0, 0) || !scalar(no_senders, 1)) return 4;
    // At the same make-send count, a new request fires immediately.
    if (!subscribe(port, no_senders, 1) || !scalar(no_senders, 1)) return 5;
    return 0;
}

static int check_queued_senders(void) {
    u32 port = allocate(1);
    if (!port || !subscribe(port, no_senders, 1)) return 28;
    Notification msg = {.bits = copy_send, .size = 28, .remote = port, .id = 125};
    if (call(-31, (word)&msg, 1, msg.size, 0, 0, 0)) return 29;
    msg.id = 126;
    if (call(-31, (word)&msg, 1, msg.size, 0, 0, 0)) return 30;
    // Both queued messages still hold a send right after the user drops its last reference.
    if (call(-18, task, port, 0, 0, 0, 0) || poll(inbox, &msg) != timed_out) return 31;
    // Without MACH_RCV_LARGE the short receive discards only the first message.
    if (call(-31, (word)&msg, 2 | 0x100, 0, 24, port, 0) != too_large) return 32;
    if (poll(inbox, &msg) != timed_out) return 33;
    if (poll(port, &msg) || msg.local != port || msg.id != 126) return 34;
    if (!scalar(no_senders, 1) || poll(inbox, &msg) != timed_out) return 35;
    return 0;
}

static int check_port_destroyed(void) {
    u32 port = allocate(0), type;
    if (!port || !subscribe(port, port_destroyed, 0)) return 6;
    Notification msg = {.bits = make_send, .size = 24, .remote = port, .id = 123};
    if (call(-31, (word)&msg, 1, 24, 0, 0, 0)) return 7;
    if (call(-19, task, port, 1, -1, 0, 0) || poll(inbox, &msg)) return 8;
    if (msg.local != inbox || msg.id != port_destroyed || msg.size != 40 ||
        !(msg.bits & 0x80000000u) || msg.port.count != 1 || msg.port.type ||
        msg.port.disposition != move_receive) return 9;
    // The returned receive right still owns the original queue, even if renamed.
    u32 recovered = msg.port.name;
    if (call(-76, task, recovered, (word)&type, 0, 0, 0) || type != receive_right) return 10;
    if (poll(recovered, &msg) || msg.local != recovered || msg.id != 123) return 11;
    return 0;
}

static int check_dead_name(void) {
    u32 port = allocate(1), type;
    if (!port || !subscribe(port, dead_name, 0)) return 12;
    if (call(-19, task, port, 1, -1, 0, 0) || !scalar(dead_name, port)) return 13;
    if (call(-76, task, port, (word)&type, 0, 0, 0) || type != dead_right) return 14;
    // One reference came from the send right, the other from the notification.
    if (call(-18, task, port, 0, 0, 0, 0) ||
        call(-76, task, port, (word)&type, 0, 0, 0) || type != dead_right) return 15;
    if (call(-18, task, port, 0, 0, 0, 0) ||
        call(-76, task, port, (word)&type, 0, 0, 0) != invalid_name) return 16;
    return 0;
}

static int check_send_possible(void) {
    // MPO_QLIMIT | MPO_INSERT_SEND_RIGHT, capacity one.
    u32 options[] = {0x12, 1, 0, 0}, port = 0;
    if (call(-24, task, (word)options, 0, (word)&port, 0, 0) || !port) return 18;
    Notification msg = {.bits = copy_send, .size = 24, .remote = port, .id = 124};
    if (call(-31, (word)&msg, 1, 24, 0, 0, 0)) return 19;
    if (!subscribe(port, send_possible, 1) || poll(inbox, &msg) != timed_out) return 20;
    if (poll(port, &msg) || msg.id != 124 || !scalar(send_possible, port)) return 21;
    return 0;
}

static int check_send_once(void) {
    u32 port = allocate(1);
    if (!port || !subscribe(port, no_senders, 1)) return 22;
    Notification msg;
    // Replace, then cancel. Each operation returns the previous notification right.
    for (int replace = 1; replace >= 0; --replace) {
        u32 previous = 0, type;
        if (call8(-77, task, port, no_senders, 1, replace ? inbox : 0,
                  replace ? make_once : move_once, (word)&previous, 0) || !previous) return 23;
        if (call(-76, task, previous, (word)&type, 0, 0, 0) ||
            type != once_right || poll(inbox, &msg) != timed_out) return 24;
        if (call(-18, task, previous, 0, 0, 0, 0) || poll(inbox, &msg)) return 25;
        if (msg.id != send_once || msg.size != 24 || msg.remote || msg.local != inbox ||
            (msg.bits & 0x80000000u)) return 26;
    }
    // The cancellation left no subscription to fire when the last sender goes away.
    if (call(-18, task, port, 0, 0, 0, 0) || poll(inbox, &msg) != timed_out) return 27;
    return 0;
}

int main(void) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    inbox = allocate(0);
    if (!task || !inbox) return 1;
    int error = check_no_senders();
    if (error) return error;
    error = check_queued_senders();
    if (error) return error;
    error = check_port_destroyed();
    if (error) return error;
    error = check_dead_name();
    if (error) return error;
    error = check_send_possible();
    if (error) return error;
    error = check_send_once();
    if (error) return error;
    Notification msg;
    return poll(inbox, &msg) == timed_out ? 0 : 17;
}
