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
    note_delete = 1, note_write = 2, note_extend = 4, note_attrib = 8, note_link = 16, note_rename = 32,
    note_revoke = 64,
    immediate = 1, errors = 2, workq = 0x20, kevent_worker = 0x80000,
    send_msg = 1, receive_msg = 2, timeout = 0x100, timed_out = 0x10004003,
    make_send = 20, header_size = 24, event_only = 0x8000, create_exclusive = 0xa01
};
static unsigned replies;
static int watched;
static unsigned interests = note_delete | note_write | note_rename;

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

static int regular_file(void) {
    const char *path = "/Data/item", *moved = "/Data/moved";
    Event result;
    Message msg;
    char byte;
    int writer = call(5, (word)path, create_exclusive, 0600, 0, 0, 0);
    if (writer < 3 || output(writer, "abc", 3) != 3) return 17;
    watched = call(5, (word)path, event_only, 0, 0, 0, 0);
    if (watched < 3 || call(3, watched, (word)&byte, 1, 0, 0, 0) != -9) return 18; // EBADF
    // These two mixed masks occur during Aidoku startup. Neither an
    // ordinary rename nor an unlink should be reported as revocation.
    interests = note_delete | note_link | note_rename | note_revoke;
    if (update(registration_flags, &result)) return 28;
    if (call(154, writer, (word)"b", 1, 1, 0, 0) != 1 || receive(&msg, 100) != timed_out) return 30;
    interests |= note_attrib;
    if (update(registration_flags, &result) || call(201, writer, 4, 0, 0, 0, 0) ||
        receive(&msg, 2000) || msg.id != note_attrib || call(201, writer, 3, 0, 0, 0, 0)) return 29;
    if (update(remove | enable | specific, &result)) return 37;
    interests |= note_write | note_extend;
    if (update(registration_flags, &result)) return 19;

    // Keep the writer open. Its last-write timestamp can lag on Windows.
    // pwrite replaces the middle byte without moving the cursor from EOF.
    if (call(154, writer, (word)"X", 1, 1, 0, 0) != 1 ||
        receive(&msg, 2000) || msg.id != note_write) return 20;
    if (output(writer, "d", 1) != 1 || receive(&msg, 150) != timed_out) return 21;
    if (update(enable | specific, &result) || receive(&msg, 2000) ||
        msg.id != (note_write | note_extend)) return 22;
    // Shrinking with ftruncate reports NOTE_ATTRIB, never NOTE_EXTEND.
    if (update(enable | specific, &result) || call(201, writer, 1, 0, 0, 0, 0) ||
        receive(&msg, 2000) || (msg.id & ~note_write) != note_attrib) return 23;
    if (update(enable | specific, &result) || call(128, (word)path, (word)moved, 0, 0, 0, 0) ||
        receive(&msg, 2000) || !(msg.id & note_rename)) return 24;
    // A replacement at the original name isn't the watched file.
    if (update(enable | specific, &result) || !create(path) || receive(&msg, 100) != timed_out) return 25;
    if (call(10, (word)moved, 0, 0, 0, 0, 0) || receive(&msg, 2000) ||
        !(msg.id & note_delete) || (msg.id & note_revoke)) return 26;
    if (update(remove | enable | specific, &result) || close_fd(watched) || close_fd(writer) ||
        call(10, (word)path, 0, 0, 0, 0, 0) || receive(&msg, 100) != timed_out) return 27;
    return 0;
}

// The Windows test process performs each operation after seeing the
// corresponding marker. No guest write or truncation can trigger an event.
static int external_file(void) {
    Event result;
    Message msg;
    watched = call(5, (word)"/Data/external", event_only, 0, 0, 0, 0);
    interests |= note_extend | note_attrib | note_link;
    if (watched < 3 || update(registration_flags, &result)) return 40;
    static const unsigned expected[] = {note_write, note_write | note_extend, note_attrib,
        note_attrib, note_link, note_link, note_rename, note_delete | note_link};
    char marker[] = "/Data/ready0";
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        if (i && update(enable | specific, &result)) return 41;
        marker[sizeof marker - 2] = '0' + i;
        if (!create(marker)) return 42;
        if (receive(&msg, 4000) || msg.id != expected[i]) return 43 + i;
    }
    if (update(remove | enable | specific, &result) || close_fd(watched)) return 51;
    return 0;
}

int main(int argc, char **argv) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    if (call(-16, task, 1, (word)&replies, 0, 0, 0) || !replies) return 3;
    if (argc > 1 && argv[1][0] == 'w') return external_file();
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
    int status = regular_file();
    if (status) return status;
    static const char ok[] = "vnode ok\n";
    return output(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 16;
}
