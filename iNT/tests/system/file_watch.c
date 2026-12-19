// Use the device's libdispatch and the libSystem umbrella without an Apple SDK.
typedef unsigned long word;
typedef unsigned long long u64;
extern int open(const char *, int, ...);
extern int close(int);
extern long read(int, void *, word);
extern long write(int, const void *, word);
extern int rename(const char *, const char *);
extern int unlink(const char *);
extern int pthread_main_np(void);
extern const char _dispatch_source_type_vnode;
extern void *dispatch_get_global_queue(long, word);
extern void *dispatch_source_create(const void *, word, word, void *);
extern word dispatch_source_get_handle(void *);
extern word dispatch_source_get_mask(void *);
extern word dispatch_source_get_data(void *);
extern void dispatch_source_set_registration_handler_f(void *, void (*)(void *));
extern void dispatch_source_set_event_handler_f(void *, void (*)(void *));
extern void dispatch_source_set_cancel_handler_f(void *, void (*)(void *));
extern void dispatch_source_cancel(void *);
extern void dispatch_set_context(void *, void *);
extern void dispatch_resume(void *);
extern void dispatch_release(void *);
extern void *dispatch_semaphore_create(long);
extern long dispatch_semaphore_signal(void *);
extern long dispatch_semaphore_wait(void *, u64);
extern u64 dispatch_time(u64, long long);

enum {
    event_only = 0x8000, write_only = 1, append = 8,
    removed = 1, written = 2, extended = 4, renamed = 32, revoked = 64,
    interests = removed | written | extended | renamed | revoked,
    registered = 0x10000, cancelled = 0x20000, invalid = 0x40000
};
static const char path[] = "/Data/watch.txt", moved[] = "/Data/renamed.txt";
static int fd;
static void *source, *done;
static _Atomic word received;

static void notify(void *context, word flags) {
    if (context != &fd || pthread_main_np()) flags = invalid;
    if (flags != cancelled && (dispatch_source_get_handle(source) != (word)fd ||
                               dispatch_source_get_mask(source) != interests)) flags = invalid;
    received |= flags;
    dispatch_semaphore_signal(done);
}

static void ready(void *context) { notify(context, registered); }
static void changed(void *context) { notify(context, dispatch_source_get_data(source)); }
static void stopped(void *context) { notify(context, cancelled); }

static int expect(word flags) {
    u64 deadline = dispatch_time(0, 5000000000LL);
    word seen = 0;
    do {
        if (dispatch_semaphore_wait(done, deadline)) return 0;
        seen |= __c11_atomic_exchange(&received, 0, __ATOMIC_SEQ_CST);
        if (seen & ~flags) return 0;
    } while (seen != flags);
    return 1;
}

static int update(int flags) {
    int writer = open(path, write_only | flags);
    return writer >= 0 && write(writer, "X", 1) == 1 && !close(writer);
}

int main(void) {
    fd = open(path, event_only);
    char byte;
    if (fd < 3 || read(fd, &byte, 1) != -1) return 1;
    void *queue = dispatch_get_global_queue(0, 0);
    done = dispatch_semaphore_create(0);
    if (!queue || !done) return 2;
    source = dispatch_source_create(&_dispatch_source_type_vnode, fd, interests, queue);
    if (!source) return 3;
    dispatch_set_context(source, &fd);
    dispatch_source_set_registration_handler_f(source, ready);
    dispatch_source_set_event_handler_f(source, changed);
    dispatch_source_set_cancel_handler_f(source, stopped);
    dispatch_resume(source);
    if (!expect(registered)) return 4;
    // Python seeds a nonempty file. A same-size write must not report growth.
    if (!update(0) || !expect(written)) return 5;
    if (!update(append) || !expect(written | extended)) return 6;
    if (rename(path, moved) || !expect(renamed)) return 7;
    if (unlink(moved) || !expect(removed)) return 8;
    dispatch_source_cancel(source);
    if (!expect(cancelled)) return 9;
    dispatch_release(source);
    dispatch_release(done);
    if (close(fd)) return 10;
    static const char ok[] = "file watch ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 11;
}
