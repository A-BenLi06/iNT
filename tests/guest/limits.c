#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum { stack = 3, nofile = 8, posix = 0x1000, efault = 14, einval = 22, emfile = 24 };
struct limits { word current, maximum; };
_Static_assert(sizeof(struct limits) == 16, "Darwin LP64 rlimit");

static long get_limit(unsigned resource, struct limits *out) {
    return call(194, resource, (word)out, 0, 0, 0, 0);
}
static long open_null(void) {
    return call(5, (word)"/dev/null", 0, 0, 0, 0, 0);
}
static long close_fd(word fd) {
    return call(6, fd, 0, 0, 0, 0, 0);
}

int main(void) {
    struct limits native = {0}, strict = {0};
    CHECK(get_limit(stack, &native) == 0);
    CHECK(get_limit(stack | posix, &strict) == 0);
    // Zig links this fixture with a 16 MiB LC_MAIN stack.
    CHECK(native.current == (16u << 20) && native.maximum == native.current);
    CHECK(strict.current == native.current && strict.maximum == native.maximum);
    CHECK(get_limit(stack, 0) == -efault);
    CHECK(get_limit(nofile, &native) == 0);
    CHECK(get_limit(nofile | posix, &strict) == 0);
    CHECK(native.current == strict.current && native.maximum == strict.maximum);
    CHECK(native.current > 3 && native.current <= 0x7fffffff && native.current <= native.maximum);
    CHECK(get_limit(nofile, 0) == -efault);
    CHECK(get_limit(nofile | posix, (struct limits *)(word)-8) == -efault);
    CHECK(get_limit(nofile | 0x2000, &strict) == -einval);

    // Only stdin, stdout and stderr are inherited. Derive the last usable
    // descriptor from the reported soft limit, independently of the host.
    for (word fd = 3; fd < native.current; ++fd) CHECK(open_null() == (long)fd);
    CHECK(open_null() == -emfile);
    CHECK(get_limit(nofile | posix, &strict) == 0);
    CHECK(native.current == strict.current && native.maximum == strict.maximum);
    word hole = 3 + (native.current - 3) / 2;
    CHECK(close_fd(hole) == 0);
    CHECK(open_null() == (long)hole);
    CHECK(open_null() == -emfile);
    for (word fd = 3; fd < native.current; ++fd) CHECK(close_fd(fd) == 0);
    CHECK(open_null() == 3 && close_fd(3) == 0);
    static const char ok[] = "limits ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
