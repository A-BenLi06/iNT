#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

// Darwin bsd/sys/guarded.h and bsd/kern/syscalls.master.
enum {
    guard_close = 1, guard_dup = 2, guard_write = 16,
    cloexec = 0x1000000, create_exclusive_rw = 0xa02,
    guarded_open_np = 441, guarded_close_np = 442,
    guarded_write_np = 485, guarded_pwrite_np = 486,
    eperm = 1, ebadf = 9, efault = 14, einval = 22
};

static const char path[] = "/Data/guarded.bin";
static long guarded_open(const word *guard, unsigned guards, unsigned flags) {
    return call(guarded_open_np, (word)path, (word)guard, guards, flags, 0600, 0);
}

int main(void) {
    const word key = 0x789abcdef0123456UL, copy = key, zero = 0;
    const word wrong = key ^ (1UL << 62); // Same low word, different 64-bit credential.
    const unsigned guards = guard_close | guard_dup | guard_write;
    const unsigned flags = create_exclusive_rw | cloexec;
    // Validation precedes creation. O_EXCL detects any file left by a failed open.
    CHECK(guarded_open(&key, guards, create_exclusive_rw) == -einval);
    CHECK(guarded_open(&key, guards & ~guard_dup, flags) == -einval);
    CHECK(guarded_open(&key, guards | 0x20, flags) == -einval);
    CHECK(guarded_open(&zero, guards, flags) == -einval);
    CHECK(guarded_open(0, guards, flags) == -efault);
    int fd = guarded_open(&key, guards, flags);
    CHECK(fd >= 3);
    CHECK(call(92, fd, 1, 0, 0, 0, 0) == 1); // F_GETFD
    CHECK(call(92, fd, 2, 0, 0, 0, 0) == -eperm); // F_SETFD
    CHECK(call(41, fd, 0, 0, 0, 0, 0) == -eperm); // GUARD_DUP
    CHECK(call(92, fd, 1, 0, 0, 0, 0) == 1);

    CHECK(call(guarded_write_np, fd, (word)&copy, (word)"abc", 3, 0, 0) == 3);
    CHECK(output(fd, "!", 1) == -eperm);
    CHECK(call(154, fd, (word)"!", 1, 0, 0, 0) == -eperm);
    CHECK(call(guarded_write_np, fd, (word)&wrong, (word)"!", 1, 0, 0) == -eperm);
    CHECK(call(guarded_write_np, fd, (word)&wrong, (word)"!", 0, 0, 0) == -eperm);
    CHECK(call(guarded_pwrite_np, fd, (word)&wrong, (word)"!", 1, 0, 0) == -eperm);
    CHECK(call(guarded_write_np, fd, 0, (word)"!", 1, 0, 0) == -efault);
    CHECK(call(guarded_pwrite_np, fd, (word)&key, (word)"X", 1, 1, 0) == 1);
    CHECK(call(199, fd, 0, 1, 0, 0, 0) == 3); // pwrite leaves the cursor unchanged.
    CHECK(call(6, fd, 0, 0, 0, 0, 0) == -eperm);
    CHECK(call(guarded_close_np, fd, (word)&wrong, 0, 0, 0, 0) == -eperm);
    CHECK(call(guarded_close_np, fd, 0, 0, 0, 0, 0) == -efault);
    CHECK(call(92, fd, 1, 0, 0, 0, 0) == 1);
    // GUARD_WRITE leaves ordinary reads available after rejected operations.
    char bytes[4];
    CHECK(call(199, fd, 0, 0, 0, 0, 0) == 0);
    CHECK(call(3, fd, (word)bytes, sizeof bytes, 0, 0, 0) == 3);
    CHECK(bytes[0] == 'a' && bytes[1] == 'X' && bytes[2] == 'c');
    CHECK(call(guarded_close_np, fd, (word)&copy, 0, 0, 0, 0) == 0);
    CHECK(call(guarded_close_np, fd, (word)&key, 0, 0, 0, 0) == -ebadf);

    // A guard without GUARD_WRITE or GUARD_CLOSE permits ordinary write/close.
    fd = guarded_open(&key, guard_dup, cloexec | 2);
    CHECK(fd >= 3 && output(fd, "d", 1) == 1);
    CHECK(call(6, fd, 0, 0, 0, 0, 0) == 0);
    CHECK(call(10, (word)path, 0, 0, 0, 0, 0) == 0);
    static const char ok[] = "guarded file ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
