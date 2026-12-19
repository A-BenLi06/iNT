#include "calls.h"

typedef struct {
    word ident;
    short filter;
    unsigned short flags;
    unsigned qos;
    word udata;
    unsigned fflags, xflags;
    long data;
    word ext[4];
} Event;
_Static_assert(sizeof(Event) == 72, "kevent_qos_s");

typedef struct {
    unsigned bits, size, remote, local, voucher, id;
    unsigned trailer_type, trailer_size;
} Message;
enum {
    timer = -7, add = 1, remove = 2, enable = 4, disable = 8, oneshot = 16, clear = 32,
    absolute = 8, leeway = 16, machtime = 256, kevent_worker = 0x80000,
    send_msg = 1, receive_msg = 2, timeout = 0x100, timed_out = 0x10004003,
    make_send = 20, header_size = 24
};
static unsigned replies;

static word now(void) {
    return call(-3, 0, 0, 0, 0, 0, 0);
}
static long update(Event *change) {
    return call8(374, -1, (word)change, 1, 0, 0, 0, 0, 0x22);
}
static long receive(Message *msg, unsigned milliseconds) {
    return call(-31, (word)msg, receive_msg | timeout, 0, sizeof *msg, replies, milliseconds);
}
static void fail(word status) {
    call(1, status, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static void worker(word self, word port, word stack, Event *list, word flags, word count) {
    if (!self || !port || stack >= self || !(flags & kevent_worker) || !list || count != 1) fail(31);
    if (list->filter != timer || (list->flags & (clear | oneshot)) != (clear | oneshot)) fail(32);
    if (list->data < 1 || (list->ident == 2 && list->data != 1)) fail(33);
    if (!list->udata || now() < list->udata) fail(34);
    Message msg = {.bits = make_send, .size = header_size, .remote = replies, .id = list->ident};
    if (call(-31, (word)&msg, send_msg, header_size, 0, 0, 0)) fail(35);
    call(368, 0x40, 0, 0, 0, 0, 0);
    fail(36);
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), ratio[2];
    if (call(-16, task, 1, (word)&replies, 0, 0, 0) || !replies) return 3;
    if (call(-89, (word)ratio, 0, 0, 0, 0, 0) || !ratio[0] || !ratio[1]) return 4;
    word delay = 2000000ul * ratio[1] / ratio[0];
    Message msg;

    // No runnable threads until the timer wakes a worker to send the reply.
    Event relative = {.ident = 1, .filter = timer, .flags = add | oneshot, .qos = 0x8ff, .data = 2};
    relative.udata = now() + delay;
    if (update(&relative) || receive(&msg, 500) || msg.id != 1 || now() < relative.udata) return 5;
    relative.flags = remove;
    if (update(&relative) != -2) return 6;

    // A disabled expired deadline must not fire, even when the other wait times out.
    Event deadline = {.ident = 2, .filter = timer, .flags = add | disable, .qos = 0x8ff,
                      .fflags = absolute | machtime | leeway, .ext = {0, delay / 4}};
    deadline.data = deadline.udata = now() + delay;
    if (update(&deadline) || receive(&msg, 5) != timed_out) return 7;
    // Replace the expired deadline. NOTE_ABSOLUTE implies EV_ONESHOT.
    deadline.flags = add | enable;
    deadline.data = deadline.udata = now() + delay;
    if (update(&deadline) || receive(&msg, 500) || msg.id != 2 || now() < deadline.udata) return 8;
    deadline.flags = remove;
    if (update(&deadline) != -2 || receive(&msg, 0) != timed_out) return 9;
    return 0;
}
