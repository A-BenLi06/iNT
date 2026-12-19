// Classic Darwin kqueue, including libinfo's shared socket and EV_CLEAR
// user wakeups. Use only an in-process socket pair.
#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    read_fd = 3, close_fd = 6, dup_fd = 41, socketpair = 135,
    kqueue = 362, kevent = 363, kevent64 = 369, EBADF = 9, EFAULT = 14,
    EVFILT_READ = -1, EVFILT_WRITE = -2, EVFILT_USER = -10,
    EV_ADD = 1, EV_DELETE = 2, EV_ENABLE = 4, EV_ONESHOT = 16,
    EV_CLEAR = 32, EV_DISPATCH = 128, EV_EOF = 0x8000, NOTE_TRIGGER = 0x01000000,
    KEVENT_FLAG_IMMEDIATE = 1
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

static long close(int fd) { return call(close_fd, fd, 0, 0, 0, 0, 0); }
static int readable(int fd) {
    struct { int fd; short events, returned; } p = {fd, 5, -1};
    long n = call(230, (word)&p, 1, 0, 0, 0, 0);
    if (n == 1 && p.returned == 1) return 1;
    return n == 0 && !p.returned ? 0 : -1;
}
static long change(int q, const struct event *events, int count) {
    return call(kevent, q, (word)events, count, 0, 0, 0);
}
static long poll_one(int q, struct event *result) {
    const long now[2] = {0, 0};
    return call(kevent, q, 0, 0, (word)result, 1, (word)now);
}
static long poll_wide(int q, const struct event64 *change, struct event64 *result) {
    return call8(kevent64, q, (word)change, change != 0, (word)result, 1, KEVENT_FLAG_IMMEDIATE, 0, 0);
}

int main(void) {
    int sv[2];
    CHECK(!call(socketpair, 1, 1, 0, (word)sv, 0, 0)); // AF_UNIX, SOCK_STREAM
    int q = call(kqueue, 0, 0, 0, 0, 0, 0);
    CHECK(q >= 3);
    CHECK(change(q, (const struct event *)1, 1) == -EFAULT);
    struct event invalid = {999, EVFILT_READ, EV_ADD, 0, 0, 0};
    CHECK(change(q, &invalid, 1) == -EBADF);
    struct event watch[] = {
        {sv[0], EVFILT_READ, EV_ADD, 0, 0, 0x1111111122222222ul},
        {1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, 77}
    };
    CHECK(!change(q, watch, 2));
    int alias = call(dup_fd, q, 0, 0, 0, 0, 0);
    CHECK(alias >= 3 && alias != q);
    CHECK(readable(q) == 0);
    struct event event;
    const long delay[2] = {0, 20000000};
    word start = call(-3, 0, 0, 0, 0, 0, 0);
    CHECK(!call(kevent, alias, 0, 0, (word)&event, 1, (word)delay));
    CHECK((word)call(-3, 0, 0, 0, 0, 0, 0) - start >= 20 * 24000); // 24 MHz

    struct event trigger = {1, EVFILT_USER, 0, NOTE_TRIGGER | 0x80000002u, 42, 0};
    CHECK(!change(q, &trigger, 1) && !change(q, &trigger, 1));
    CHECK(readable(alias) == 1 && readable(q) == 1);
    CHECK(!close(q));
    CHECK(poll_one(alias, (struct event *)1) == -EFAULT);
    CHECK(poll_one(alias, &event) == 1 && event.filter == EVFILT_USER && event.ident == 1);
    CHECK(event.udata == 77 && event.data == 42 && event.fflags == 2);
    CHECK(!poll_one(alias, &event)); // The two triggers coalesced.
    CHECK(readable(alias) == 0);
    trigger.flags = EV_DELETE;
    CHECK(!change(alias, &trigger, 1));

    CHECK(output(sv[1], "abc", 3) == 3);
    CHECK(poll_one(alias, &event) == 1 && event.filter == EVFILT_READ);
    CHECK(event.ident == (word)sv[0] && event.udata == watch[0].udata && event.data == 3);
    CHECK(poll_one(alias, &event) == 1 && event.data == 3); // Level-triggered, no drain.
    int kept = call(dup_fd, sv[0], 0, 0, 0, 0, 0);
    CHECK(kept >= 3 && !close(sv[0]));
    CHECK(call(dup_fd, kept, 0, 0, 0, 0, 0) == sv[0]);
    CHECK(!poll_one(alias, &event)); // Same fd and socket, new descriptor.
    CHECK(!close(kept));
    watch[0].flags |= EV_ONESHOT;
    CHECK(!change(alias, watch, 1));
    CHECK(poll_one(alias, &event) == 1 && event.data == 3);
    CHECK(!poll_one(alias, &event));
    CHECK(!close(alias));

    q = call(kqueue, 0, 0, 0, 0, 0, 0);
    CHECK(q >= 3);
    struct event64 out, writable = {{sv[0], EVFILT_WRITE, EV_ADD | EV_DISPATCH, 0, 0, 5}, {9, 13}};
    CHECK(poll_wide(q, &writable, &out) == 1 && out.event.filter == EVFILT_WRITE);
    CHECK(out.event.udata == 5 && out.ext[0] == 9 && out.ext[1] == 13);
    CHECK(!poll_wide(q, 0, &out));
    writable.event.flags = EV_ENABLE;
    CHECK(poll_wide(q, &writable, &out) == 1);
    char bytes[3];
    CHECK(call(read_fd, sv[0], (word)bytes, sizeof bytes, 0, 0, 0) == 3);
    CHECK(bytes[0] == 'a' && bytes[1] == 'b' && bytes[2] == 'c');
    CHECK(!close(sv[1]));
    struct event64 end = {watch[0], {0, 0}};
    CHECK(poll_wide(q, &end, &out) == 1 && out.event.filter == EVFILT_READ);
    CHECK((out.event.flags & EV_EOF) && !out.event.data);
    CHECK(!close(sv[0]) && !close(q));
    CHECK(output(1, "kqread ok\n", 10) == 10);
    return 0;
}
