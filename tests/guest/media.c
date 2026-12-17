#include "calls.h"

enum { page = 16384, limit = 256 << 20 };

static long media(long fd, word size, word offset) {
    // PROT_READ, MAP_PRIVATE | MAP_RESILIENT_MEDIA
    return call(197, 0, size, 1, 0x4002, fd, offset);
}

static int budget(long fd) {
    // The image and stack already occupy private memory. A full media
    // reservation must fit, even after touching the last file page.
    long base = media(fd, limit, page);
    if (base <= 0) return 20;
    word last = base + limit - page;
    if (*(volatile char *)last != 'E' || media(fd, page, 0) != -12) return 21;

    // A private fixed mapping replaces one cold page. Release two more
    // (one cold, one resident) and check the exact amount of credit.
    word middle = last - 2 * page;
    if (call(197, middle, page, 3, 0x1012, -1, 0) != (long)middle) return 22;
    *(volatile char *)middle = 'P';
    if (call(73, last - page, 2 * page, 0, 0, 0, 0)) return 23;
    if (media(fd, 4 * page, 0) != -12) return 24;
    long refill = media(fd, 3 * page, limit - 2 * page);
    if (refill <= 0 || *(volatile char *)(refill + 2 * page) != 'E') return 25;
    if (*(volatile char *)middle != 'P' || media(fd, page, 0) != -12) return 26;
    return 0;
}

int main(int argc, char **argv) {
    long fd = call(5, (word)"/App/resource", 0, 0, 0, 0, 0);
    if (fd < 3) return 1;
    char mode = argc > 1 ? argv[1][0] : 0;
    if (mode == 'b') return budget(fd);

    if (call(199, fd, 37, 0, 0, 0, 0) != 37) return 2;
    long base = media(fd, 8 * page, limit - 7 * page);
    if (base <= 0) return 3;
    volatile char *data = (volatile char *)base;
    if (mode == 'w') data[0] = 'X';
    if (data[0] != 'A' || call(199, fd, 0, 1, 0, 0, 0) != 37) return 4;
    // Reuse the descriptor before the remaining pages fault in.
    if (call(6, fd, 0, 0, 0, 0, 0) || call(5, (word)"/App/media", 0, 0, 0, 0, 0) != fd) return 5;
    if (data[7 * page] != 'E' || data[7 * page + 1] || data[8 * page - 1]) return 6;
    if (call(199, fd, 0, 1, 0, 0, 0)) return 7;

    // access() copies a pathname from two cold pages in the guest.
    if (call(33, base + 2 * page - 5, 0, 0, 0, 0, 0)) return 8;
    word boundary = base + 4 * page;
    if (call(74, boundary, page, 0, 0, 0, 0)) return 9;
    if (mode == 'r') return data[4 * page];
    if (output(1, (const void *)(boundary - 4), 8) != -14) return 10;
    if (call(74, boundary, page, 1, 0, 0, 0) ||
        output(1, (const void *)(boundary - 4), 8) != 8) return 11;
    // A write upgrade and actual kernel copyout must both fail.
    if (call(74, boundary, 2 * page, 3, 0, 0, 0) != -13 ||
        call(294, boundary, 0, 0, 0, 0, 0) != -14) return 12;

    if (call(73, boundary, 2 * page, 0, 0, 0, 0)) return 13;
    if (mode == 'h') return data[4 * page];
    if (output(1, (const void *)boundary, 1) != -14) return 14;
    if (call(197, base, page, 3, 0x1012, -1, 0) != base || data[0]) return 15;
    data[0] = 'P';
    if (data[0] != 'P' || data[4 * page - 1] != 'd' || data[7 * page] != 'E') return 16;
    return 0;
}
