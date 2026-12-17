#include "calls.h"

// A failing check returns its line number as the guest exit status.
#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    search = 0x40100000, create_exclusive_rw = 0xa02,
    at_removedir = 0x80, rename_excl = 4, mnt_rdonly = 1
};

// Darwin statfs64. Check the wire offsets independently of the host definition.
struct volume {
    unsigned bsize, iosize;
    word blocks, bfree, bavail, files, ffree, fsid;
    unsigned owner, type, flags, subtype;
    char filesystem[16], mount[1024], source[1024];
    unsigned ext, reserved[7];
};
_Static_assert(sizeof(struct volume) == 2168, "statfs64 layout");

static long open_at(int dir, const char *name, unsigned flags) {
    return call(463, dir, (word)name, flags, 0600, 0, 0);
}
static long close_fd(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }
static long unlink_at(int dir, const char *name, int flags) {
    return call(472, dir, (word)name, flags, 0, 0, 0);
}
static int same(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return !*a && !*b;
}

int main(void) {
    char bytes[128];
    int home = call(5, (word)"/Data", search, 0, 0, 0, 0);
    CHECK(home >= 3);
    CHECK(call(475, home, (word)"草稿", 0700, 0, 0, 0) == 0);
    CHECK(call(475, home, (word)"草稿", 0700, 0, 0, 0) == -17); // EEXIST
    int dir = open_at(home, "草稿", search);
    CHECK(dir >= 3);
    // O_SEARCH permits lookups but neither I/O nor enumeration.
    CHECK(call(3, dir, (word)bytes, 1, 0, 0, 0) == -9);
    CHECK(output(dir, "x", 1) == -9);
    CHECK(call(344, dir, (word)bytes, sizeof bytes, 0, 0, 0) == -9);
    CHECK(call(465, home, (word)"草稿", home, (word)"存档", 0, 0) == 0);
    CHECK(open_at(home, "草稿", search) == -2);

    // This descriptor predates the directory rename. Write through it, then
    // read the result by its new absolute name.
    int fd = open_at(dir, "new", create_exclusive_rw);
    CHECK(fd >= 3);
    CHECK(output(fd, "abcdef", 6) == 6);
    CHECK(call(154, fd, (word)"XY", 2, 1, 0, 0) == 2);
    CHECK(call(199, fd, 0, 1, 0, 0, 0) == 6);
    CHECK(call(201, fd, 4, 0, 0, 0, 0) == 0);
    CHECK(call(199, fd, 0, 1, 0, 0, 0) == 6);
    CHECK(call(95, fd, 0, 0, 0, 0, 0) == 0);
    struct volume path, handle;
    CHECK(call(345, (word)"/Data/存档/new", (word)&path, 0, 0, 0, 0) == 0);
    CHECK(call(346, fd, (word)&handle, 0, 0, 0, 0) == 0);
    CHECK(path.bsize && path.blocks && path.bsize == handle.bsize && path.blocks == handle.blocks);
    CHECK(path.fsid == handle.fsid && path.flags == handle.flags && !(path.flags & mnt_rdonly));
    CHECK(same(path.mount, "/Data") && same(handle.mount, "/Data"));
    CHECK(call(346, fd, 0, 0, 0, 0, 0) == -14); // EFAULT
    CHECK(close_fd(fd) == 0);
    CHECK(call(346, fd, (word)&handle, 0, 0, 0, 0) == -9);

    // An exclusive rename cannot replace an existing file. Both entries
    // survive, and the same rename succeeds after the target is removed.
    int old = open_at(home, "saved", create_exclusive_rw);
    CHECK(old >= 3 && output(old, "O", 1) == 1 && close_fd(old) == 0);
    CHECK(call(488, dir, (word)"new", home, (word)"saved", rename_excl, 0) == -17);
    old = open_at(home, "saved", 0);
    CHECK(old >= 3 && call(3, old, (word)bytes, sizeof bytes, 0, 0, 0) == 1 && bytes[0] == 'O');
    CHECK(close_fd(old) == 0 && unlink_at(home, "saved", 0) == 0);
    CHECK(call(488, dir, (word)"new", home, (word)"saved", rename_excl, 0) == 0);
    CHECK(open_at(dir, "new", 0) == -2);
    fd = open_at(home, "saved", 0);
    CHECK(fd >= 3 && call(3, fd, (word)bytes, sizeof bytes, 0, 0, 0) == 4);
    CHECK(bytes[0] == 'a' && bytes[1] == 'X' && bytes[2] == 'Y' && bytes[3] == 'd');
    CHECK(close_fd(fd) == 0);

    CHECK(call(345, (word)"/App", (word)&path, 0, 0, 0, 0) == 0);
    CHECK((path.flags & mnt_rdonly) && same(path.mount, "/App"));
    CHECK(call(136, (word)"/App/dataops-dir", 0700, 0, 0, 0, 0) == -30);
    CHECK(call(128, (word)"saved", (word)"/App/dataops-file", 0, 0, 0, 0) == -30);
    CHECK(call(10, (word)"saved", 0, 0, 0, 0, 0) == 0);
    CHECK(close_fd(dir) == 0);
    CHECK(unlink_at(home, "存档", at_removedir) == 0);
    CHECK(unlink_at(home, "存档", at_removedir) == -2);
    CHECK(close_fd(home) == 0);
    static const char ok[] = "data operations ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
