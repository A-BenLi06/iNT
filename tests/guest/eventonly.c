#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    event_only = 0x8000, directory = 0x100000, create = 0x200, truncate = 0x400,
    enoent = 2, ebadf = 9, enotdir = 20, einval = 22
};
struct stat64 {
    int dev;
    unsigned short mode, nlink;
    word ino;
    char rest[128];
};
_Static_assert(sizeof(struct stat64) == 144, "Darwin stat64 layout");

static long open_file(const char *path, unsigned flags) {
    return call(5, (word)path, flags, 0600, 0, 0, 0);
}
static long close_fd(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }

static int check_event(const char *path, unsigned kind) {
    struct stat64 info;
    char buffer[1024];
    int fd = open_file(path, event_only);
    CHECK(fd >= 3);
    CHECK(call(339, fd, (word)&info, 0, 0, 0, 0) == 0);
    CHECK((info.mode & 0170000) == kind && info.ino);
    long flags = call(92, fd, 3, 0, 0, 0, 0); // F_GETFL
    CHECK(flags >= 0 && (flags & event_only));
    CHECK(call(92, fd, 50, (word)buffer, 0, 0, 0) == 0); // F_GETPATH
    for (word i = 0; ; ++i) {
        CHECK(buffer[i] == path[i]);
        if (!path[i]) break;
    }
    CHECK(call(3, fd, (word)buffer, 1, 0, 0, 0) == -ebadf);
    CHECK(output(fd, "!", 1) == -ebadf);
    CHECK(call(344, fd, (word)buffer, sizeof buffer, 0, 0, 0) == -ebadf);
    CHECK(close_fd(fd) == 0 && close_fd(fd) == -ebadf);
    return 0;
}

int main(void) {
    static const char dir[] = "/Data/Store", file[] = "/Data/Store/item";
    CHECK(call(136, (word)dir, 0700, 0, 0, 0, 0) == 0);
    CHECK(open_file(file, event_only | create) == -einval);
    CHECK(open_file(file, event_only) == -enoent);
    int fd = open_file(file, create | 1);
    CHECK(fd >= 3 && output(fd, "A", 1) == 1 && close_fd(fd) == 0);
    CHECK(open_file(file, event_only | truncate) == -einval);
    CHECK(open_file(file, event_only | directory) == -enotdir);
    int result = check_event(dir, 0040000);
    if (!result) result = check_event(file, 0100000);
    if (result) return result;

    // Failed flag combinations and denied writes must leave the file intact.
    char byte;
    fd = open_file(file, 0);
    CHECK(fd >= 3 && call(3, fd, (word)&byte, 1, 0, 0, 0) == 1 && byte == 'A');
    CHECK(close_fd(fd) == 0 && call(10, (word)file, 0, 0, 0, 0, 0) == 0);
    CHECK(call(137, (word)dir, 0, 0, 0, 0, 0) == 0);
    static const char ok[] = "event only ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
