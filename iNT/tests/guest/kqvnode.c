// Two classic kqueues observe one file through distinct Darwin event layouts.
#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    kqueue = 362, kevent = 363, kevent64 = 369, poll = 230, select = 93, EBADF = 9, EFAULT = 14,
    EVFILT_VNODE = -4, EV_ADD = 1, EV_ENABLE = 4, EV_DISABLE = 8, EV_ONESHOT = 16,
    EV_CLEAR = 32, EV_DISPATCH = 128, NOTE_DELETE = 1, NOTE_WRITE = 2, NOTE_EXTEND = 4,
    NOTE_ATTRIB = 8, NOTE_RENAME = 32, NOTE_REVOKE = 64, O_EVTONLY = 0x8000, create_exclusive = 0xa01
};
struct event {
    word ident;
    short filter;
    unsigned short flags;
    unsigned fflags;
    long data;
    word udata;
};
struct event64 { struct event event; word ext[2]; };
_Static_assert(sizeof(struct event) == 32 && sizeof(struct event64) == 48, "Darwin LP64 kevent");

static long close(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }
static int readable(int q, int ms) {
    struct { int fd; short events, returned; } p = {q, 5, -1};
    long n = call(poll, (word)&p, 1, ms, 0, 0, 0);
    if (n == 1 && p.returned == 1) return 1;
    return n == 0 && !p.returned ? 0 : -1;
}
static long change(int q, const struct event *e) {
    return call(kevent, q, (word)e, 1, 0, 0, 0);
}
static long read_one(int q, struct event *e, int ms) {
    long delay[] = {ms / 1000, (ms % 1000) * 1000000L};
    return call(kevent, q, 0, 0, (word)e, 1, (word)delay);
}
static long wide(int q, const struct event64 *change, struct event64 *out) {
    const long timeout[] = {2, 0};
    return call8(kevent64, q, (word)change, change != 0, (word)out, out != 0, 0, (word)timeout, 0);
}

int main(void) {
    const char *path = "/Data/item", *moved = "/Data/moved";
    int writer = call(5, (word)path, create_exclusive, 0600, 0, 0, 0);
    CHECK(writer >= 3 && output(writer, "abc", 3) == 3);
    int fd = call(5, (word)path, O_EVTONLY, 0, 0, 0, 0);
    char byte;
    CHECK(fd >= 3 && call(3, fd, (word)&byte, 1, 0, 0, 0) == -EBADF);
    int q = call(kqueue, 0, 0, 0, 0, 0, 0), q64 = call(kqueue, 0, 0, 0, 0, 0, 0);
    CHECK(q >= 3 && q64 >= 3 && q != q64);
    struct event e, watch = {fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
        NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | NOTE_RENAME | NOTE_DELETE, 0, 0x1111111122222222ul};
    struct event64 out, other = {{fd, EVFILT_VNODE, EV_ADD | EV_DISPATCH | EV_CLEAR,
        NOTE_EXTEND | NOTE_RENAME | NOTE_DELETE | NOTE_REVOKE, 0, 0x3333333344444444ul}, {9, 13}};
    CHECK(!change(q, &watch));
    CHECK(!wide(q64, &other, 0));
    word start = call(-3, 0, 0, 0, 0, 0, 0);
    CHECK(!read_one(q, &e, 20));
    CHECK((word)call(-3, 0, 0, 0, 0, 0, 0) - start >= 20 * 24000); // 24 MHz

    // pwrite leaves the cursor at EOF. Peek and failed copyout cannot
    // consume the change. The second queue did not request NOTE_WRITE.
    CHECK(call(154, writer, (word)"X", 1, 1, 0, 0) == 1);
    CHECK(readable(q, 2000) == 1 && readable(q, 0) == 1 && readable(q64, 0) == 0);
    CHECK(q < 32 && q64 < 32);
    unsigned reads = (1u << q) | (1u << q64);
    const long immediate[2] = {0, 0};
    CHECK(call(select, q64 + 1, (word)&reads, 0, 0, (word)immediate, 0) == 1 && reads == (1u << q));
    CHECK(read_one(q, (struct event *)1, 0) == -EFAULT);
    CHECK(read_one(q, &e, 0) == 1 && e.filter == EVFILT_VNODE && e.ident == (word)fd);
    CHECK(e.fflags == NOTE_WRITE && !e.data && e.udata == watch.udata && (e.flags & EV_CLEAR));
    CHECK(!read_one(q, &e, 0));

    watch.flags = EV_DISABLE;
    CHECK(!change(q, &watch) && output(writer, "d", 1) == 1);
    CHECK(readable(q, 100) == 0 && readable(q64, 2000) == 1 && readable(q64, 0) == 1);
    CHECK(wide(q64, 0, &out) == 1 && out.event.fflags == NOTE_EXTEND);
    CHECK(out.event.filter == EVFILT_VNODE && out.event.ident == (word)fd && (out.event.flags & EV_DISPATCH));
    CHECK(out.event.udata == other.event.udata && out.ext[0] == 9 && out.ext[1] == 13);
    watch.flags = EV_ENABLE;
    CHECK(!change(q, &watch) && read_one(q, &e, 2000) == 1 && e.fflags == (NOTE_WRITE | NOTE_EXTEND));
    CHECK(!call(201, writer, 1, 0, 0, 0, 0));
    CHECK(read_one(q, &e, 2000) == 1 && (e.fflags & ~NOTE_WRITE) == NOTE_ATTRIB);
    CHECK(!call(128, (word)path, (word)moved, 0, 0, 0, 0));
    CHECK(read_one(q, &e, 2000) == 1 && e.fflags == NOTE_RENAME);
    CHECK(readable(q64, 100) == 0); // EV_DISPATCH disabled only this queue.
    other.event.flags = EV_ENABLE;
    CHECK(wide(q64, &other, &out) == 1 && out.event.fflags == NOTE_RENAME);

    // Reuse the same fd for the same object. Neither an undrained change
    // nor the old watch itself may leak to the new descriptor.
    CHECK(call(154, writer, (word)"Y", 1, 0, 0, 0) == 1 && readable(q, 2000) == 1);
    CHECK(!close(fd) && call(5, (word)moved, O_EVTONLY, 0, 0, 0, 0) == fd);
    CHECK(call(154, writer, (word)"Z", 1, 0, 0, 0) == 1 && !read_one(q, &e, 100));
    watch.flags = EV_ADD | EV_ONESHOT;
    CHECK(!change(q, &watch));
    other.event.flags = EV_ADD | EV_CLEAR;
    CHECK(!wide(q64, &other, 0));
    CHECK(call(154, writer, (word)"A", 1, 0, 0, 0) == 1);
    CHECK(read_one(q, &e, 2000) == 1 && e.fflags == NOTE_WRITE && (e.flags & EV_ONESHOT));
    CHECK(!read_one(q, &e, 0));
    watch.flags = EV_ADD | EV_CLEAR;
    watch.fflags = NOTE_REVOKE;
    CHECK(!change(q, &watch));
    CHECK(!call(10, (word)moved, 0, 0, 0, 0, 0));
    CHECK(wide(q64, 0, &out) == 1 && out.event.fflags == NOTE_DELETE);
    CHECK(!read_one(q, &e, 100));
    CHECK(!close(fd) && !close(writer) && !close(q64) && !close(q));
    CHECK(output(1, "kqvnode ok\n", 11) == 11);
    return 0;
}
