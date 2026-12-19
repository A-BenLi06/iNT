#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum { create_exclusive_rw = 0xa02, cloexec = 0x1000000, ebadf = 9 };
static const char path[] = "/Data/duplicate.bin";

static long duplicate(int fd) { return call(41, fd, 0, 0, 0, 0, 0); }
static long close_fd(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }
static long position(int fd) { return call(199, fd, 0, 1, 0, 0, 0); }
static long fd_flags(int fd) { return call(92, fd, 1, 0, 0, 0, 0); }
static int next_byte(int fd, char expected) {
    char ch;
    return call(3, fd, (word)&ch, 1, 0, 0, 0) == 1 && ch == expected;
}

int main(void) {
    CHECK(duplicate(-1) == -ebadf);
    int original = call(5, (word)path, create_exclusive_rw | cloexec, 0600, 0, 0, 0);
    CHECK(original >= 3 && output(original, "ab", 2) == 2);
    int copy = duplicate(original);
    CHECK(copy >= 3 && copy != original);

    // FD_CLOEXEC belongs to the descriptor. The file position belongs
    // to the open file description, including seeks through either fd.
    CHECK(fd_flags(original) == 1 && fd_flags(copy) == 0);
    CHECK(position(copy) == 2 && output(copy, "cd", 2) == 2);
    CHECK(position(original) == 4);
    CHECK(call(199, copy, 0, 0, 0, 0, 0) == 0);
    CHECK(next_byte(original, 'a') && next_byte(copy, 'b'));
    CHECK(close_fd(original) == 0 && duplicate(original) == -ebadf);
    CHECK(next_byte(copy, 'c'));

    // Reopening the same path recycles the slot with an independent
    // cursor. The surviving duplicate still points at the previous open.
    int fresh = call(5, (word)path, 0, 0, 0, 0, 0);
    CHECK(fresh == original && next_byte(fresh, 'a'));
    CHECK(next_byte(copy, 'd') && position(fresh) == 1);
    CHECK(close_fd(copy) == 0 && duplicate(copy) == -ebadf);
    int reader = duplicate(fresh);
    CHECK(reader == copy && output(reader, "!", 1) == -ebadf);
    CHECK(next_byte(reader, 'b') && close_fd(reader) == 0);
    CHECK(next_byte(fresh, 'c') && close_fd(fresh) == 0);
    CHECK(call(10, (word)path, 0, 0, 0, 0, 0) == 0);
    static const char ok[] = "duplicate ok\n";
    int console = duplicate(1);
    CHECK(console >= 3 && close_fd(1) == 0);
    CHECK(output(console, ok, sizeof ok - 1) == sizeof ok - 1 && close_fd(console) == 0);
    return 0;
}
