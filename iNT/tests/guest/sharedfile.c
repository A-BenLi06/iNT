#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum { page = 16 * 1024, read_only = 1, read_write = 3, read_exec = 5, map_shared = 1 };

// Deliberately start inside a 64 KiB Windows allocation unit.
static long map_second(long fd, word length, int prot) {
    return call(197, 0, length, prot, map_shared, fd, page);
}

int main(void) {
    const word path = (word)"/Data/shared.bin";
    long fd = call(5, path, 0xa02, 0600, 0, 0, 0); // O_RDWR | O_CREAT | O_EXCL
    CHECK(fd >= 3 && call(201, fd, 3 * page, 0, 0, 0, 0) == 0);
    long reader = call(5, path, 0, 0, 0, 0, 0);
    CHECK(reader >= 3 && reader != fd);
    CHECK(map_second(reader, page, read_write) == -13);
    CHECK(map_second(fd, page, read_exec) == -13);
    long observer = map_second(reader, page, read_only);
    CHECK(observer > 0 && observer % page == 0);
    CHECK(call(74, observer, page, read_write, 0, 0, 0) == -13);

    long first = map_second(fd, 2 * page, read_write);
    long second = map_second(fd, page, read_write);
    CHECK(first > 0 && second > 0 && first % page == 0 && second % page == 0);
    CHECK(second < first || second >= first + 2 * page);
    CHECK(call(74, first, page, read_exec, 0, 0, 0) == -13);
    volatile char *a = (volatile char *)first, *b = (volatile char *)second;
    const volatile char *ro = (const volatile char *)observer;
    CHECK(!a[0] && !b[1] && !ro[page - 1]);
    a[0] = 'A';
    CHECK(b[0] == 'A' && ro[0] == 'A');
    b[1] = 'B';
    CHECK(a[1] == 'B' && ro[1] == 'B');
    char bytes[2];
    CHECK(call(153, reader, (word)bytes, sizeof bytes, page, 0, 0) == sizeof bytes);
    CHECK(bytes[0] == 'A' && bytes[1] == 'B');

    // Each view keeps the underlying file alive independently of its fd.
    CHECK(call(6, reader, 0, 0, 0, 0, 0) == 0 && call(6, fd, 0, 0, 0, 0, 0) == 0);
    b[2] = 'C';
    CHECK(a[2] == 'C' && ro[2] == 'C');
    a[page - 1] = 'Z';
    CHECK(b[page - 1] == 'Z' && ro[page - 1] == 'Z');

    // Remove the leading page of the longer view. Its tail and both aliases
    // must still work, but the removed address must reject guest copies.
    CHECK(call(73, first, page, 0, 0, 0, 0) == 0);
    CHECK(output(1, (const char *)first, 1) == -14);
    b[3] = 'D';
    CHECK(ro[3] == 'D');
    a[page] = 'E';
    a[2 * page - 1] = 'F';
    CHECK(call(73, second, page, 0, 0, 0, 0) == 0);
    CHECK(ro[0] == 'A' && ro[3] == 'D' && ro[page - 1] == 'Z');
    CHECK(call(73, observer, page, 0, 0, 0, 0) == 0);
    CHECK(call(73, first + page, page, 0, 0, 0, 0) == 0);

    static const char ok[] = "shared file ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
