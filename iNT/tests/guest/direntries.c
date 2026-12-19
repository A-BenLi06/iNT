#include "calls.h"

typedef struct {
    word inode, next;
    unsigned short size, length;
    unsigned char type;
    char name[];
} Entry;
_Static_assert(__builtin_offsetof(Entry, name) == 21, "Darwin dirent64");
enum { directory = 0x100000, folder = 4, regular = 8 };
static word buffer[128];

static long list(long fd, word size, word *base) {
    return call(344, fd, (word)buffer, size, (word)base, 0, 0);
}
static int valid(const Entry *e, word left) {
    if (left < 24 || e->size > left || (e->size & 7) || e->size < 22 + e->length) return 0;
    for (unsigned i = 0; i < e->length; ++i) if (!e->name[i]) return 0;
    for (unsigned i = 21 + e->length; i < e->size; ++i) if (((const char *)e)[i]) return 0;
    return 1;
}
static int same(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static word inode(long fd) {
    word stat[18];
    return call(339, fd, (word)stat, 0, 0, 0, 0) ? 0 : stat[1];
}

static int attributes(long dir, long lib) {
    unsigned request[] = {5, 0x2b, 0, 0, 0, 0}; // name, device, type, object ID
    unsigned out[32];
    const word path = (word)"/App/Frameworks/libadd.dylib";
    word stat[18];
    if (call(339, lib, (word)stat, 0, 0, 0, 0)) return 15;
    if (call(220, path, (word)request, (word)out, sizeof out, 1, 0)) return 16;
    if (out[0] != 44 || out[1] != 24 || out[2] != 13 || out[3] != (unsigned)stat[0] ||
        out[4] != 1 || (out[5] | ((word)out[6] << 32)) != stat[1] ||
        !same((char *)&out[7], "libadd.dylib")) return 17;
    if (call(220, (word)"/App/Frameworks/", (word)request, (word)out, sizeof out, 0, 0) ||
        out[4] != 2 || (out[5] | ((word)out[6] << 32)) != inode(dir) ||
        !same((char *)&out[7], "Frameworks")) return 18;
    // The returned mask precedes the two independent string references.
    request[1] = 0x8800002b;
    if (call(220, path, (word)request, (word)out, sizeof out, 0x29, 0) ||
        out[0] != 104 || out[1] != request[1] || out[2] || out[3] || out[4] || out[5] ||
        out[6] != 32 || out[7] != sizeof "libadd.dylib" || out[9] != 1 ||
        out[12] != 24 || out[13] != sizeof "/App/Frameworks/libadd.dylib" ||
        !same((char *)&out[14], "libadd.dylib") || !same((char *)&out[18], (char *)path)) return 24;
    request[1] = 1;
    out[1] = 77;
    if (call(220, path, (word)request, (word)out, 4, 4, 0) || out[0] != 28 || out[1] != 77) return 19;
    if (call(220, path, (word)request, (word)out, 4, 0, 0) || out[0] != 4 || out[1] != 77) return 20;
    if (call(220, path, (word)request, 0, 4, 0, 0) != -14 ||
        call(220, path, 0, (word)out, sizeof out, 0, 0) != -14) return 21;
    if (call(220, (word)"/App/missing", (word)request, (word)out, sizeof out, 0, 0) != -2) return 22;
    request[0] = 4;
    if (call(220, path, (word)request, (word)out, sizeof out, 0, 0) != -22) return 23;
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 1) return 1;
    const char *executable = argv[0];
    for (const char *p = executable; *p; ++p) if (*p == '/') executable = p + 1;
    long root = call(5, (word)"/App", directory, 0, 0, 0, 0);
    long dir = call(5, (word)"/App/Frameworks", directory, 0, 0, 0, 0);
    long lib = call(463, dir, (word)"libadd.dylib", 0, 0, 0, 0);
    if (root < 0 || dir < 0 || lib < 0) return 2;
    int error = attributes(dir, lib);
    if (error) return error;
    word base = -1;
    if (list(-1, 40, &base) != -9 || list(lib, 40, &base) != -20) return 3;
    if (list(dir, 1, &base) != -22) return 4;
    // A 40-byte buffer fits only one record, including libadd.dylib.
    word next = 0, libraryCookie = 0;
    int found = 0;
    for (;;) {
        long bytes = list(dir, 40, &base);
        if (bytes < 0 || bytes > 40 || base != next) return 5;
        if (!bytes) break;
        const Entry *e = (void *)buffer;
        if (!valid(e, bytes) || e->size != bytes || e->next == base) return 6;
        next = e->next;
        if (same(e->name, "libadd.dylib")) {
            if (found++ || e->type != regular || !e->inode || e->inode != inode(lib)) return 7;
            libraryCookie = base;
        }
    }
    if (!found || (word)call(199, dir, 0, 1, 0, 0, 0) != next) return 8;
    if ((word)call(199, dir, libraryCookie, 0, 0, 0, 0) != libraryCookie ||
        list(dir, 40, &base) != 40 || base != libraryCookie || buffer[0] != inode(lib)) return 9;

    // The installed test bundle has a UTF-8 executable name. A large read
    // reports EOF separately from the record bytes and hides the host parent.
    buffer[127] = -1;
    long bytes = list(root, sizeof buffer, &base);
    if (bytes <= 0 || bytes > 1020 || base || (buffer[127] >> 32) != 1) return 10;
    int seen = 0;
    for (long offset = 0; offset < bytes;) {
        const Entry *e = (void *)((char *)buffer + offset);
        if (!valid(e, bytes - offset)) return 11;
        if (same(e->name, "..") && e->inode != inode(root)) return 12;
        if (same(e->name, "Frameworks") && e->type == folder && e->inode == inode(dir)) seen |= 1;
        if (same(e->name, executable) && e->type == regular) seen |= 2;
        offset += e->size;
    }
    if (seen != 3 || list(root, sizeof buffer, &base) || !base) return 13;
    if (call(6, lib, 0, 0, 0, 0, 0) || call(6, dir, 0, 0, 0, 0, 0) ||
        call(6, root, 0, 0, 0, 0, 0) || list(dir, 40, &base) != -9) return 14;
    return 0;
}
