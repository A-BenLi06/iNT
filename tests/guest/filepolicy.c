#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum { ebadf = 9, esrch = 3, efault = 14, erofs = 30, enotsup = 45, enosys = 78 };
static long query(int number, const word *args) {
    return call(381, (word)"Sandbox", number, (word)args, 0, 0, 0);
}

int main(void) {
    word result = 99, pid = call(20, 0, 0, 0, 0, 0, 0);
    word check[] = {(word)&result, pid, (word)"syscall-unix", 0x41, 41};
    CHECK(query(2, check) == 0 && result == 0);
    check[1] = pid + 1;
    CHECK(query(2, check) == -esrch);
    check[1] = pid;
    check[4] = 42;
    CHECK(query(2, check) == -enosys);
    CHECK(query(12, 0) == -efault);

    word path = (word)"/Data/prefs";
    int fd = call(5, path, 0xa00, 0600, 0, 0, 0);
    CHECK(fd >= 3);
    CHECK(call(15, path, 0644, 0, 0, 0, 0) == 0);
    CHECK(call(124, fd, 0644, 0, 0, 0, 0) == 0);
    CHECK(call(15, path, 0755, 0, 0, 0, 0) == -enotsup);
    CHECK(call(124, fd, 0600, 0, 0, 0, 0) == -enotsup);
    struct { long sec; int usec, pad; } times[] = {{1699999998, 100, 7}, {1700000000, 765432, 9}};
    CHECK(call(138, path, (word)times, 0, 0, 0, 0) == 0);
    word info[18] = {0};
    CHECK(call(339, fd, (word)info, 0, 0, 0, 0) == 0);
    CHECK(info[4] == 1699999998 && info[5] == 100000 && info[6] == 1700000000 && info[7] == 765432000);
    word securitySize = 0x1122334455667788, securityBuffer = 0x55;
    for (unsigned trap = 341; trap <= 343; ++trap) {
        word file = trap == 343 ? (word)fd : path;
        securitySize = ~0ul;
        CHECK(call(trap, file, (word)info, (word)&securityBuffer, (word)&securitySize, 0, 0) == 0);
        CHECK(securitySize == 0 && securityBuffer == 0x55 && info[6] == 1700000000);
        CHECK(call(trap, file, (word)info, (word)&securityBuffer, 1, 0, 0) == -efault);
        CHECK(call(trap, file, (word)info, 0, 1, 0, 0) == 0);
    }
    securitySize = 17;
    CHECK(call(342, (word)"/Data/does-not-exist", (word)info, (word)&securityBuffer, (word)&securitySize, 0, 0) == -2);
    CHECK(call(342, (word)"/App/../Data/prefs", (word)info, (word)&securityBuffer, (word)&securitySize, 0, 0) == -13);
    CHECK(securitySize == 17);
    times[1].usec = 1000000;
    CHECK(call(138, path, (word)times, 0, 0, 0, 0) == -22);
    times[1].usec = 0;
    times[1].sec = 0x7fffffffffffffff;
    CHECK(call(138, path, (word)times, 0, 0, 0, 0) == -84);
    CHECK(call(138, path, 1, 0, 0, 0, 0) == -efault);
    CHECK(call(339, fd, (word)info, 0, 0, 0, 0) == 0 && info[7] == 765432000);
    CHECK(call(138, path, 0, 0, 0, 0, 0) == 0);
    CHECK(call(138, (word)"/App/page.png", 0, 0, 0, 0, 0) == -erofs);
    CHECK(call(241, fd, 0, 0, 0, 0, 0) == -enotsup);
    CHECK(call(241, fd, (word)&securityBuffer, sizeof securityBuffer, 0x20, 0, 0) == -enotsup);
    CHECK(securityBuffer == 0x55 && call(241, fd, 0, 0, 8, 0, 0) == -22);
    int queue = call(362, 0, 0, 0, 0, 0, 0);
    CHECK(queue >= 3 && call(241, queue, 0, 0, 0, 0, 0) == -22);
    CHECK(call(6, queue, 0, 0, 0, 0, 0) == 0);
    word access[] = {fd, 0x102};
    CHECK(query(12, access) == 0);
    CHECK(output(fd, "!", 1) == -ebadf);
    CHECK(call(6, fd, 0, 0, 0, 0, 0) == 0 && query(12, access) == -ebadf);
    CHECK(call(124, fd, 0644, 0, 0, 0, 0) == -ebadf);
    CHECK(call(343, fd, (word)info, (word)&securityBuffer, (word)&securitySize, 0, 0) == -ebadf);
    CHECK(call(241, fd, 0, 0, 0, 0, 0) == -ebadf);
    check[2] = (word)"file-write-data";
    check[3] = 1;
    check[4] = path;
    result = 99;
    CHECK(query(2, check) == 0 && result == 0);
    CHECK(call(10, path, 0, 0, 0, 0, 0) == 0);

    check[4] = (word)"/App";
    CHECK(call(15, check[4], 0555, 0, 0, 0, 0) == -erofs);
    CHECK(query(2, check) == 0 && result == 1);
    check[2] = (word)"file-read-data";
    CHECK(query(2, check) == 0 && result == 0);
    access[0] = call(5, check[4], 0x100000, 0, 0, 0, 0);
    CHECK(query(12, access) == -erofs);
    access[1] = ~0ul;
    CHECK(query(12, access) == -enotsup);
    CHECK(call(6, access[0], 0, 0, 0, 0, 0) == 0);
    static const char ok[] = "file policy ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
