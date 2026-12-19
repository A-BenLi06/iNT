#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    readv = 120, writev = 121, readv_nocancel = 411, writev_nocancel = 412,
    eperm = 1, ebadf = 9, efault = 14, einval = 22
};
struct iovec { void *base; word length; };
static long vector(long number, int fd, struct iovec *buffers, int count) {
    return call(number, fd, (word)buffers, count, 0, 0, 0);
}

int main(void) {
    static const char path[] = "/Data/vector.bin";
    int fd = call(5, (word)path, 0xa02, 0600, 0, 0, 0); // O_RDWR | O_CREAT | O_EXCL
    CHECK(fd >= 3);
    static struct iovec empty[1024];
    CHECK(vector(writev, fd, empty, 0) == -einval);
    CHECK(vector(readv, fd, empty, -1) == -einval);
    CHECK(vector(readv, fd, empty, 1025) == -einval);
    CHECK(vector(writev, fd, empty, 1024) == 0);
    CHECK(vector(readv, -1, empty, 1) == -ebadf);
    CHECK(vector(writev, fd, 0, 1) == -efault);

    // Reject overflows before transferring even the first valid byte.
    struct iovec invalid[] = {{"!", 1}, {0, 0x7fffffffffffffffUL}};
    CHECK(vector(writev, fd, invalid, 2) == -einval);
    invalid[1].length = 0x8000000000000000UL;
    CHECK(vector(readv, fd, invalid + 1, 1) == -einval);
    invalid[1].length = 1;
    CHECK(vector(writev, fd, invalid + 1, 1) == -efault);

    struct iovec out[] = {{"abc", 3}, {0, 0}, {"def", 3}};
    CHECK(vector(writev, fd, out, 3) == 6);
    CHECK(call(199, fd, 0, 0, 0, 0, 0) == 0);
    CHECK(vector(readv, fd, out, 1) == -efault); // read-only literal
    CHECK(vector(readv, fd, invalid + 1, 1) == -efault);

    // A destination can overlap the descriptor array. Its original contents
    // must be used even after the first byte overwrites the next pointer.
    char pair[2];
    struct iovec alias[] = {{&alias[1].base, 1}, {pair, sizeof pair}};
    CHECK(vector(readv, fd, alias, 2) == 3);
    CHECK(*(char *)&alias[1].base == 'a' && pair[0] == 'b' && pair[1] == 'c');

    // EOF partway through the second entry leaves its tail and all later
    // entries untouched, including an otherwise invalid address.
    char tail[] = "????";
    struct iovec in[] = {{tail, 1}, {tail + 1, 3}, {0, 1}};
    CHECK(vector(readv_nocancel, fd, in, 3) == 3);
    CHECK(tail[0] == 'd' && tail[1] == 'e' && tail[2] == 'f' && tail[3] == '?');
    CHECK(vector(readv, fd, in, 3) == 0);
    CHECK(call(6, fd, 0, 0, 0, 0, 0) == 0);

    fd = call(5, (word)path, 0, 0, 0, 0, 0);
    CHECK(fd >= 3 && vector(writev_nocancel, fd, out, 3) == -ebadf);
    CHECK(call(6, fd, 0, 0, 0, 0, 0) == 0);
    const word key = 123;
    fd = call(441, (word)path, (word)&key, 2 | 16, 0x1000002, 0600, 0); // GUARD_DUP | GUARD_WRITE
    CHECK(fd >= 3 && vector(writev, fd, out, 3) == -eperm);
    CHECK(vector(writev_nocancel, fd, empty, 1) == -eperm);
    CHECK(call(442, fd, (word)&key, 0, 0, 0, 0) == 0);

    struct iovec message[] = {{"vector ", 7}, {"ok\n", 3}};
    CHECK(vector(writev_nocancel, 1, message, 2) == 10);
    CHECK(vector(writev, 2, message, 2) == 10);
    return 0;
}
