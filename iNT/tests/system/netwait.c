// SPDX-License-Identifier: GPL-3.0-or-later
// The loopback server only echoes a complete request. A host-blocking read
// on the single guest CPU would prevent the dispatch worker from sending it.
extern int socket(int, int, int);
extern int connect(int, const void *, unsigned);
extern long read(int, void *, unsigned long);
extern long write(int, const void *, unsigned long);
extern int close(int);
extern int memcmp(const void *, const void *, unsigned long);
extern int pthread_main_np(void);
extern void *dispatch_get_global_queue(long, unsigned long);
extern void dispatch_async_f(void *, void *, void (*)(void *));
extern _Noreturn void _exit(int);

static const char request[] = "netwait\n";
static _Atomic int phase;

static void sender(void *context) {
    int fd = *(int *)context;
    if (pthread_main_np()) _exit(5);
    phase = 1;
    while (phase != 2) { }
    for (unsigned sent = 0; sent < sizeof request - 1;) {
        long n = write(fd, request + sent, sizeof request - 1 - sent);
        if (n <= 0) _exit(6);
        sent += n;
    }
}

int main(int argc, char **argv) {
    if (argc != 2 || !pthread_main_np()) return 1;
    unsigned port = 0;
    for (const char *p = argv[1]; *p; ++p) {
        if (*p < '0' || *p > '9') return 1;
        port = port * 10 + (*p - '0');
        if (port > 65535) return 1;
    }
    if (!port) return 1;

    enum { AF_INET = 2, SOCK_STREAM = 1 };
    unsigned char server[16] = {16, AF_INET, port >> 8, port, 127, 0, 0, 1};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 2;
    if (connect(fd, server, sizeof server)) return 3;
    void *queue = dispatch_get_global_queue(0, 0);
    if (!queue) return 4;
    dispatch_async_f(queue, &fd, sender);

    // The worker can start before dispatch_async_f returns. Hand it the
    // turn to write immediately before read, without a timer or a syscall.
    char reply[sizeof request - 1];
    while (phase != 1) { }
    phase = 2;
    for (unsigned used = 0; used < sizeof reply;) {
        long n = read(fd, reply + used, sizeof reply - used);
        if (n <= 0) return 7;
        used += n;
    }
    if (memcmp(reply, request, sizeof reply) || !pthread_main_np()) return 8;
    if (close(fd)) return 9;
    static const char ok[] = "netwait ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 10;
}
