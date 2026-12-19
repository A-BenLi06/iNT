#include "calls.h"

extern void *_platform_memmove(void *, const void *, word);
enum { page = 16384, bytes = 4 * page };

static unsigned char pattern(word i) {
    return (unsigned char)(i * 197 + (i >> 7) + 13);
}

int main(int argc, char **argv) {
    long address = call(197, 0, bytes, 3, 0x41002, -1, 0); // anonymous private mmap
    if (address <= 0) return 1;
    unsigned char *buf = (unsigned char *)address;
    if (argc != 2) return 6;
    if (argv[1][0] == 'n') return 0;
    if (argv[1][0] != 'm') {
        if (!argv[1][0] || argv[1][1] != '-') return 6;
        int hole = argv[1][2] == 'h', read = argv[1][0] == 'r';
        if (call(hole ? 73 : 74, address + page, page, read ? 0 : 1, 0, 0, 0)) return 2;
        // The second page of one buffer is absent or protected. The
        // host must decline the whole operation and leave the fault to ARM.
        unsigned char *cross = buf + page - 128, *normal = buf + 3 * page;
        _platform_memmove(read ? normal : cross, read ? cross : normal, 512);
        return 3;
    }
    const word tests[][3] = {
        {1, 0, 0}, {0, 1, 255}, {1, 0, 256}, {0, 1, 257},
        {page - 129, page - 19, 513}, {page - 19, page - 129, 513},
        {page, page, page}, {2 * page + 1, 3, page}, {0, 2 * page, page + 1}
    };
    for (word j = 0; j < sizeof(tests) / sizeof(*tests); ++j) {
        word d = tests[j][0], s = tests[j][1], n = tests[j][2];
        for (word i = 0; i < bytes; ++i) buf[i] = pattern(i);
        if (_platform_memmove(buf + d, buf + s, n) != buf + d) return 4;
        for (word i = 0; i < bytes; ++i)
            if (buf[i] != pattern(i >= d && i - d < n ? s + (i - d) : i)) return 5;
    }
    return 0;
}
