#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    read_fd = 3, close_fd = 6, dup = 41, pipe = 42, fcntl = 92, select = 93,
    pipe2 = 148, poll = 230, lseek = 199,
    F_GETFD = 1, F_GETFL = 3, F_SETFL = 4,
    O_WRONLY = 1, O_NONBLOCK = 4, O_CLOEXEC = 0x1000000, O_CLOFORK = 0x8000000,
    POLLIN = 1, POLLOUT = 4, POLLHUP = 16,
    EBADF = 9, EINVAL = 22, EMFILE = 24, ESPIPE = 29, EPIPE = 32, EAGAIN = 35
};

struct pollfd { int fd; short events, revents; };
struct timeval { long seconds; int micros; };
static char fill[512];

static long pair(int number, word flags, int fds[2]) {
    register word x0 __asm__("x0") = (word)fds;
    register word x1 __asm__("x1") = flags;
    register long x16 __asm__("x16") = number;
    __asm__ volatile("svc #0x80\n cneg x0, x0, cs"
                     : "+r"(x0), "+r"(x1) : "r"(x16) : "cc", "memory");
    if ((long)x0 < 0) return (long)x0;
    fds[0] = (int)x0;
    fds[1] = (int)x1;
    return 0;
}

static long control(int fd, int command, int flags) {
    return call(fcntl, fd, command, flags, 0, 0, 0);
}

static long read_into(int fd, char* buffer, word count) {
    return call(read_fd, fd, (word)buffer, count, 0, 0, 0);
}

static long close(int fd) { return call(close_fd, fd, 0, 0, 0, 0, 0); }

int main(void) {
    int fds[2];
    char buf[512];
    CHECK(!pair(pipe, 0, fds));
    int reader = fds[0], writer = fds[1];
    CHECK(reader == 3 && writer == 4);
    CHECK(control(reader, F_GETFL, 0) == 0 && control(writer, F_GETFL, 0) == O_WRONLY);
    CHECK(control(reader, F_SETFL, O_NONBLOCK) == 0);
    CHECK(read_into(reader, buf, 1) == -EAGAIN);
    CHECK(read_into(writer, buf, 1) == -EBADF && output(reader, "x", 1) == -EBADF);
    CHECK(call(lseek, reader, 0, 0, 0, 0, 0) == -ESPIPE);
    struct pollfd watches[] = {{reader, POLLIN | POLLOUT, 0}, {writer, POLLIN | POLLOUT, 0}};
    CHECK(call(poll, (word)watches, 2, 0, 0, 0, 0) == 1);
    CHECK(watches[0].revents == 0 && watches[1].revents == POLLOUT);
    CHECK(output(writer, "hello", 5) == 5);
    unsigned readfds = (1u << reader) | (1u << writer);
    const struct timeval now = {0, 0};
    CHECK(call(select, writer + 1, (word)&readfds, 0, 0, (word)&now, 0) == 1);
    CHECK(readfds == (1u << reader));
    int alias = call(dup, writer, 0, 0, 0, 0, 0);
    CHECK(alias >= 0 && !close(writer));
    CHECK(read_into(reader, buf, 2) == 2 && buf[0] == 'h' && buf[1] == 'e');
    CHECK(!close(alias));
    CHECK(call(poll, (word)watches, 1, 0, 0, 0, 0) == 1);
    CHECK(watches[0].revents == (POLLIN | POLLHUP));
    CHECK(read_into(reader, buf, sizeof buf) == 3 && buf[0] == 'l' && buf[2] == 'o');
    CHECK(read_into(reader, buf, 1) == 0 && !close(reader));

    CHECK(pair(pipe2, 2, fds) == -EINVAL);
    CHECK(!pair(pipe2, O_NONBLOCK | O_CLOEXEC | O_CLOFORK, fds));
    reader = fds[0];
    writer = fds[1];
    CHECK(control(writer, F_GETFD, 0) == 3);
    CHECK(control(writer, F_GETFL, 0) == (O_WRONLY | O_NONBLOCK));
    while (output(writer, fill, sizeof fill) == sizeof fill) {}
    while (output(writer, fill, 1) == 1) {}
    CHECK(read_into(reader, buf, 1) == 1);
    CHECK(output(writer, "xy", 2) == -EAGAIN);
    CHECK(output(writer, "z", 1) == 1);
    CHECK(!close(reader) && output(writer, "x", 1) == -EPIPE);
    CHECK(!close(writer));

    // With exactly one slot left, creation must unwind the first descriptor.
    int limit = 3;
    while (call(dup, 0, 0, 0, 0, 0, 0) == limit) ++limit;
    CHECK(limit > 4 && !close(limit - 1));
    CHECK(pair(pipe, 0, fds) == -EMFILE);
    CHECK(call(dup, 0, 0, 0, 0, 0, 0) == limit - 1);
    return 0;
}
