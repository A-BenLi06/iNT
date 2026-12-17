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
    vnode = -4, add = 1, remove = 2, enable = 4, clear = 32, dispatch = 128, specific = 256,
    vanished = 512, event_error = 0x4000, registration_flags = add | enable | clear | dispatch | specific | vanished,
    note_delete = 1, note_write = 2, note_rename = 32, interests = note_delete | note_write | note_rename,
    immediate = 1, errors = 2, workq = 0x20, kevent_worker = 0x80000,
    send_msg = 1, receive_msg = 2, timeout = 0x100, timed_out = 0x10004003,
    make_send = 20, header_size = 24, event_only = 0x8000, create_exclusive = 0xa01
};
static unsigned replies;
static int watched;

static long update(unsigned flags, Event *result) {
    Event change = {.ident = watched, .filter = vnode, .flags = flags, .qos = 0x2ff,
                    .udata = (word)&replies, .fflags = interests};
    return call8(374, -1, (word)&change, 1, (word)result, 1, 0, 0, workq | immediate | errors);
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
    if (list->ident != (word)watched || list->filter != vnode || list->udata != (word)&replies) fail(32);
    if (list->flags & (vanished | event_error) || !(list->flags & dispatch)) fail(33);
    if (!list->fflags || (list->fflags & ~interests)) fail(34);
    Message msg = {.bits = make_send, .size = header_size, .remote = replies, .id = list->fflags};
    if (call(-31, (word)&msg, send_msg, header_size, 0, 0, 0)) fail(35);
    call(368, 0x40, 0, 0, 0, 0, 0); // WQOPS_THREAD_KEVENT_RETURN
    fail(36);
}

static long close_fd(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }
static int create(const char *path) {
    int fd = call(5, (word)path, create_exclusive, 0600, 0, 0, 0);
    return fd >= 3 && !close_fd(fd);
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    if (call(-16, task, 1, (word)&replies, 0, 0, 0) || !replies) return 3;
    const char *dir = "/Data/Store", *moved = "/Data/Renamed";
    if (call(136, (word)dir, 0700, 0, 0, 0, 0)) return 4;
    watched = call(5, (word)dir, event_only, 0, 0, 0, 0);
    Event result;
    Message msg;
    if (watched < 3 || update(registration_flags, &result)) return 5;
    // A sibling change does not affect this directory.
    if (!create("/Data/sibling") || receive(&msg, 100) != timed_out) return 6;
    if (!create("/Data/Store/a") || receive(&msg, 2000) || msg.id != note_write) return 7;

    // EV_DISPATCH disables delivery, but a change while disabled is
    // pending when the same udata-specific registration is enabled again.
    if (!create("/Data/Store/b") || receive(&msg, 150) != timed_out) return 8;
    if (update(enable | specific, &result) || receive(&msg, 2000) || msg.id != note_write) return 9;
    if (update(enable | specific, &result) || receive(&msg, 100) != timed_out) return 10;
    if (call(128, (word)dir, (word)moved, 0, 0, 0, 0)) return 11;
    if (receive(&msg, 2000) || !(msg.id & note_rename)) return 12;

    if (update(remove | enable | specific, &result) || close_fd(watched)) return 13;
    if (update(registration_flags, &result) != 1 || !(result.flags & event_error) || result.data != 9) return 14;
    if (call(10, (word)"/Data/Renamed/a", 0, 0, 0, 0, 0) ||
        call(10, (word)"/Data/Renamed/b", 0, 0, 0, 0, 0) ||
        call(10, (word)"/Data/sibling", 0, 0, 0, 0, 0) ||
        call(137, (word)moved, 0, 0, 0, 0, 0) || receive(&msg, 100) != timed_out) return 15;
    static const char ok[] = "vnode ok\n";
    return output(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 16;
}
