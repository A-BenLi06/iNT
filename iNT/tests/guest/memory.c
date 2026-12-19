#include "calls.h"

static volatile char zero_fill[32768];

int main(int argc, char **argv) {
    const word page = 16384;
    if (zero_fill[page] || zero_fill[0]) return 1;
    zero_fill[page] = 1;
    if (call(20, 0, 0, 0, 0, 0, 0) <= 0) return 2;
    if (call(9999, 0, 0, 0, 0, 0, 0) != -78) return 3;
    if (output(3, "x", 1) != -9 || output(1, 0, 1) != -14) return 4;
    long base = call(197, 0, page + 1, 3, 0x1002, -1, 0);
    if (base <= 0 || base % page) return 5;
    volatile char *data = (volatile char *)base;
    if (data[2 * page - 1]) return 6;
    data[page - 1] = 'A';
    data[page] = 'B';
    if (output(1, (const char *)base + page - 1, 2) != 2) return 7;
    if (call(74, base + page, 1, 0, 0, 0, 0)) return 8;
    if (output(1, (const char *)base + page - 1, 2) != -14) return 9;
    if (argc > 1 && argv[1][0] == 'p') data[page] = 1;
    if (call(73, base, page * 2, 0, 0, 0, 0)) return 10;
    if (output(1, (const char *)base, 1) != -14) return 11;
    if (argc > 1 && argv[1][0] == 'u') return data[0];
    if (output(2, "ok\n", 3) != 3) return 12;
    call(1, 17, 0, 0, 0, 0, 0);
    return 13;
}
