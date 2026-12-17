#include "calls.h"

typedef unsigned u32;
typedef struct {
    int dev;
    unsigned short mode, nlink;
    word ino;
    u32 uid, gid, rdev, pad;
    long times[8], size, blocks;
    int blksize, flags, gen, spare;
    word reserved[2];
} Stat;
_Static_assert(sizeof(Stat) == 144, "Darwin stat64 layout");

static long pread_at(long fd, void *data, word size, word pos) {
    return call(153, fd, (word)data, size, pos, 0, 0);
}

static long map_file(word address, word size, int perms, long fd, word pos) {
    return call(197, address, size, perms, address ? 0x12 : 2, fd, pos);
}

int main(void) {
    const word path = (word)"/App/Frameworks/libadd.dylib";
    const word page = 16384;
    long fd = call(5, path, 0, 0, 0, 0, 0);
    if (fd < 3) return 1;
    Stat byname, byfd;
    if (call(338, path, (word)&byname, 0, 0, 0, 0) ||
        call(339, fd, (word)&byfd, 0, 0, 0, 0)) return 2;
    if (byname.dev != byfd.dev || byname.ino != byfd.ino || !byfd.ino ||
        byname.size != byfd.size || byfd.size <= 32 || (byname.mode & 0222)) return 3;
    if (call(339, fd, 1, 0, 0, 0, 0) != -14) return 4;
    if (call(338, (word)"//App///Frameworks//libadd.dylib", (word)&byname, 0, 0, 0, 0) ||
        byname.ino != byfd.ino || byname.dev != byfd.dev) return 21;
    if (call(338, (word)"/App/Frameworks/libadd.dylib/", (word)&byname, 0, 0, 0, 0) != -20) return 22;
    if (call(338, (word)"//App/../Data/", (word)&byname, 0, 0, 0, 0) != -13) return 23;
    if (call(199, fd, 7, 0, 0, 0, 0) != 7) return 5;
    u32 header[8];
    if (pread_at(fd, header, sizeof header, 0) != sizeof header ||
        header[0] != 0xfeedfacf || header[3] != 6) return 6;
    if (pread_at(fd, header, 1, byfd.size) || pread_at(fd, header, 1, -1) != -22) return 7;

    long copy = map_file(0, byfd.size, 3, fd, 0);
    if (copy <= 0 || *(u32*)copy != header[0]) return 8;
    *(volatile u32*)copy = 0;
    if (pread_at(fd, header, 4, 0) != 4 || header[0] != 0xfeedfacf) return 9;
    if (map_file(0, page, 7, fd, 0) != -13 || map_file(0, 1, 1, fd, 1) != -22) return 10;
    long shared = call(197, 0, page, 1, 0x40001, fd, 0);
    if (shared <= 0 || *(u32 *)shared != header[0]) return 24;
    if (call(74, shared, page, 3, 0, 0, 0) != -13 || call(73, shared, page, 0, 0, 0, 0)) return 25;
    if (call(197, 0, page, 3, 1, fd, 0) != -13 || call(197, 0, page, 1, 3, fd, 0) != -22) return 26;
    const word resilient = 0x4000, span = (byfd.size + page - 1) & ~(page - 1);
    long resource = call(197, 0, span + page, 1, 0x40002 | resilient, fd, 0);
    if (resource <= 0 || *(u32 *)resource != header[0]) return 27;
    for (word i = byfd.size; i < span + page; ++i)
        if (((volatile char *)resource)[i]) return 28;
    if (call(74, resource, page, 3, 0, 0, 0) != -13 ||
        call(73, resource, span + page, 0, 0, 0, 0)) return 29;
    if (call(197, 0, page, 1, 0x1002 | resilient, -1, 0) != -22 ||
        call(197, 0, page, 5, 2 | resilient, fd, 0) != -13) return 30;

    // Resolve _add through the library's symbol table so the test has no
    // dependency on a particular linker's section offsets or command order.
    word offset = 0, textSize = 0;
    u32 *cmd = (u32*)(copy + 32);
    for (u32 i = 0; i < header[4]; ++i, cmd += cmd[1] / 4) {
        if (cmd[0] == 0x19 && ((word*)cmd)[5] == 0) textSize = ((word*)cmd)[6];
        if (cmd[0] != 2) continue;
        for (u32 j = 0; j < cmd[3]; ++j) {
            u32 *symbol = (u32*)(copy + cmd[2] + 16 * j);
            const char *s = (char*)(copy + cmd[4] + symbol[0]);
            if (s[0] == '_' && s[1] == 'a' && s[2] == 'd' && s[3] == 'd' && !s[4])
                offset = ((word*)symbol)[1];
        }
    }
    if (!offset || offset >= textSize) return 11;
    word base = 0, task = call(-28, 0, 0, 0, 0, 0, 0);
    if (call(-10, task, (word)&base, textSize, 1, 0, 0)) return 12;
    *(volatile char*)base = 'X';
    if (map_file(base, page, 1, fd, (byfd.size + page - 1) & ~(page - 1)) != -22 ||
        *(volatile char*)base != 'X') return 13;
    if ((word)map_file(base, textSize, 5, fd, 0) != base) return 14;
    if (call(74, base, textSize, 3, 0, 0, 0) != -13) return 15;
    if (call(199, fd, 0, 1, 0, 0, 0) != 7 || call(6, fd, 0, 0, 0, 0, 0)) return 16;
    if (call(73, copy, byfd.size, 0, 0, 0, 0)) return 17;
    long (*add)(long, long) = (void*)(base + offset);
    long value = add(17, 25);
    if (call(-12, task, base, textSize, 0, 0, 0)) return 18;
    return (int)value;
}
