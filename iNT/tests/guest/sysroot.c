#include "calls.h"

static int standalone(const char *image, const char *sibling) {
    word dir[18], file[18], buffer[128], base = 0;
    if (call(338, (word)"/App/", (word)dir, 0, 0, 0, 0) ||
        (dir[0] >> 32 & 0177777) != 0040555) return 1;
    long fd = call(5, (word)"/App", 0x100000, 0, 0, 0, 0);
    if (fd < 3 || call(338, (word)image, (word)file, 0, 0, 0, 0)) return 2;
    if (call(463, fd, (word)sibling, 0, 0, 0, 0) != -2 ||
        call(5, (word)"/App", 1, 0, 0, 0, 0) != -30) return 3;
    if (call(344, fd, (word)buffer, 1, (word)&base, 0, 0) != -22) return 4;
    long bytes = call(344, fd, (word)buffer, sizeof buffer, (word)&base, 0, 0);
    if (bytes <= 0 || bytes > 1020 || base || (buffer[127] >> 32) != 1) return 5;
    for (long pos = 0; pos < bytes;) {
        const unsigned char *entry = (const unsigned char *)buffer + pos;
        if (bytes - pos < 24) return 6;
        unsigned size = entry[16] | entry[17] << 8, length = entry[18] | entry[19] << 8;
        if ((size & 7) || size > bytes - pos || size < 22 + length || entry[21 + length]) return 7;
        if (entry[20] != 4 && entry[20] != 8) return 8;
        if (buffer[pos / 8] != (entry[20] == 4 ? dir[1] : file[1])) return 9;
        if (output(1, entry + 21, length + 1) != length + 1) return 10;
        pos += size;
    }
    if (call(344, fd, (word)buffer, sizeof buffer, (word)&base, 0, 0) || base != 3) return 11;
    if (call(199, fd, 0, 0, 0, 0, 0) ||
        call(344, fd, (word)buffer, 24, (word)&base, 0, 0) != 24 || base) return 12;
    return call(6, fd, 0, 0, 0, 0, 0);
}

int main(int argc, char **argv) {
    if (argc == 2) return standalone(argv[0], argv[1]);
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
