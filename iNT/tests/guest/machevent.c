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
    unsigned bits, size, remote, local, voucher, id, payload;
    unsigned trailer_type, trailer_size;
} Message;
_Static_assert(sizeof(Message) == 36, "Mach message with a minimal trailer");
enum {
    add = 1, enable = 4, oneshot = 16, dispatch = 128, specific = 256, vanished = 512, machport = -8,
    immediate = 1, errors = 2, workloop = 0x400,
    kevent_worker = 0x80000, workloop_worker = 0x400000,
    send_msg = 1, receive_msg = 2, timeout = 0x100, message_size = 28
};
static const word loop_id = 0x12345678abcdef00ul;
static unsigned receive_port;
static volatile unsigned deliveries;

static void fail(word status) {
    call(1, status, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static void worker(word self, word port, word stack, Event *list, word flags, word count) {
    if (!self || !port || stack >= self || !list || count != 1) fail(31);
    if (!(flags & kevent_worker) || !(flags & workloop_worker)) fail(32);
    if (*(word *)((word)list - sizeof(word)) != loop_id) fail(33);
    if (list->filter != machport || list->ident != receive_port ||
        list->udata != (word)&deliveries || list->fflags) fail(34);
    if (!deliveries) {
        if (list->flags & vanished) fail(39);
        // XNU reports the message plus its trailer in ext[1], unlike msgh_size.
        if (!list->ext[0] || list->ext[1] != sizeof(Message)) fail(35);
        const Message *msg = (const Message *)list->ext[0];
        if (msg->size != message_size || msg->remote || msg->local != receive_port ||
            msg->id != 100 || msg->payload != 123 || msg->trailer_type || msg->trailer_size != 8) fail(36);
        const unsigned *aux = (const unsigned *)(msg + 1);
        if (list->ext[3] != 12 || aux[0] != 12 || aux[1] || aux[2] != 789) fail(38);
    } else {
        // XNU reports a vanished source as a one-shot dispatch event without message data.
        if (deliveries != 1 || list->flags != (dispatch | specific | oneshot | vanished)) fail(40);
        if (list->data || list->xflags || list->ext[0] || list->ext[1] ||
            list->ext[2] || list->ext[3]) fail(41);
    }
    ++deliveries;
    call(368, 0x100, 0, 0, 0, 0, 0); // WQOPS_THREAD_WORKLOOP_RETURN
    fail(37);
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    if (!task || call(-16, task, 1, (word)&receive_port, 0, 0, 0) || !receive_port) return 3;
    if (call(-21, task, receive_port, receive_port, 20, 0, 0)) return 4;
    Event change = {.ident = receive_port, .filter = machport, .flags = add | dispatch | specific | vanished,
                    .qos = 0x8ff, .udata = (word)&deliveries, .fflags = receive_msg};
    Event result;
    if (call8(375, loop_id, (word)&change, 1, (word)&result, 1, 0, 0,
              workloop | immediate | errors) || deliveries) return 5;
    Message msg = {.bits = 19, .size = message_size, .remote = receive_port, .id = 100, .payload = 123};
    unsigned aux[] = {0, 0, 789};
    word vectors[] = {(word)&msg, 0, message_size, (word)aux, 0, sizeof aux};
    if (call8(-47, (word)vectors, 0x100000001ul, (2ul << 32) | 19, receive_port,
              100ul << 32, 0, 0, 0) || deliveries != 1) return 6;

    // The worker consumed the first message. EV_DISPATCH leaves the second queued.
    msg.id = 101;
    msg.payload = 456;
    if (call(-31, (word)&msg, send_msg, message_size, 0, 0, 0) || deliveries != 1) return 7;
    if (call(-31, (word)&msg, receive_msg | timeout, 0, sizeof msg, receive_port, 0) ||
        msg.id != 101 || msg.payload != 456 || msg.local != receive_port) return 8;
    if (call(-31, (word)&msg, receive_msg | timeout, 0, sizeof msg, receive_port, 0)
        != 0x10004003) return 9;

    // Re-enable the same registration before destroying the receive and send rights.
    change.flags = enable | specific;
    if (call8(375, loop_id, (word)&change, 1, (word)&result, 1, 0, 0,
              workloop | immediate | errors) || deliveries != 1) return 10;
    if (call(-25, task, receive_port, -1, 0, 0, 0) || deliveries != 2) return 11;
    return 0;
}
