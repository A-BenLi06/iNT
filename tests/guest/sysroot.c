#include "calls.h"

int main(void) {
    word base = 0;
    if (call(294, (word)&base, 0, 0, 0, 0, 0) || !base) return 1;
    if (output(1, (const void *)base, 7) != 7) return 2;
    const char *loader = "/usr/lib/dyld";
    if (call(5, (word)loader, 1, 0, 0, 0, 0) != -30) return 3;
    if (call(5, (word)"/usr/../../outside", 0, 0, 0, 0, 0) != -13) return 4;
    if (call(5, (word)"/usr/lib/missing", 0, 0, 0, 0, 0) != -2) return 5;
    long fd = call(5, (word)loader, 0, 0, 0, 0, 0);
    if (fd < 3) return 6;
    unsigned magic;
    if (call(3, fd, (word)&magic, 4, 0, 0, 0) != 4 || magic != 0xfeedfacf) return 7;
    long root = call(5, (word)"/", 0x20100000, 0, 0, 0, 0);
    long lib = call(463, root, (word)"usr/lib", 0x100000, 0, 0, 0);
    if (root < 3 || lib < 3) return 8;
    char path[1024];
    if (call(92, lib, 50, (word)path, 0, 0, 0) || path[4] != '/' || path[8]) return 9;
    if (call(463, lib, (word)"../outside", 0, 0, 0, 0) != -13) return 10;
    word st[18];
    if (call(470, lib, (word)"dyld", (word)st, 0, 0, 0)) return 11;
    if (call(427, (word)path, 1, (word)st, st[1], 0, 0) != -28) return 12;
    if (call(427, (word)path, sizeof path, (word)st, st[1], 0, 0) != 14 || path[9] != 'd') return 13;
    if (call(6, lib, 0, 0, 0, 0, 0) || call(6, root, 0, 0, 0, 0, 0)) return 14;
    return call(6, fd, 0, 0, 0, 0, 0);
}
