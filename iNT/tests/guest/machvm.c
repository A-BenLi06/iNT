#include "calls.h"

enum { page = 16384 };

static int large_maximum(word task, int write_tail) {
    // A tagged, purgeable image buffer. Both ends of the requested range
    // are unaligned, but lowering the maximum must cover all 230 pages.
    const word size = 230 * page;
    long base = call(197, 0, size, 3, 0x41002, 0x36000000, 0);
    if (base <= 0) return 27;
    volatile unsigned char *p = (volatile unsigned char *)base;
    for (word i = 0; i < 230; ++i) p[i * page] = i + 1;
    p[size - 1] = 42;
    if (call(-14, task, base + 32, 0x396c00, 1, 1, 0)) return 28;
    if (write_tail) p[size - 1] = 0;
    for (word i = 0; i < 230; ++i) {
        if (p[i * page] != i + 1 || call(74, base + i * page, page, 3, 0, 0, 0) != -13) return 29;
    }
    if (p[size - 1] != 42 || call(73, base, size, 0, 0, 0, 0)) return 30;
    return 0;
}

static int mixed_maximum(word task, char action) {
    word base = 0;
    if (call(-10, task, (word)&base, 6 * page, 1, 0, 0)) return 31;
    volatile unsigned char *p = (volatile unsigned char *)base;
    for (word i = 0; i < 6; ++i) p[i * page] = i + 1;
    // RW, W, none, R, RW, RW becomes R, none, none, R, R, R.
    if (call(74, base + page, page, 2, 0, 0, 0) ||
        call(74, base + 2 * page, page, 0, 0, 0, 0) ||
        call(74, base + 3 * page, page, 1, 0, 0, 0) ||
        call(-14, task, base, 6 * page, 1, 1, 0)) return 32;
    if (action == 'n') return p[page];
    if (action == 'g') return p[2 * page];
    if (action == 's') p[4 * page] = 0;
    if (output(1, (void *)(base + page), 1) != -14 ||
        output(1, (void *)(base + 2 * page), 1) != -14) return 33;
    if (call(74, base + page, 2 * page, 1, 0, 0, 0)) return 34;
    for (word i = 0; i < 6; ++i) {
        if (p[i * page] != i + 1 || call(74, base + i * page, page, 3, 0, 0, 0) != -13) return 35;
    }
    return 0;
}

int main(int argc, char **argv) {
    word task = call(-28, 0, 0, 0, 0, 0, 0);
    if (argc > 1 && argv[1][0] != 'w') {
        char action = argv[1][0];
        if (action == 'l' || action == 't') return large_maximum(task, action == 't');
        return mixed_maximum(task, action);
    }
    word base = 1ul << 32;
    // Same starting hint, size alignment and VM tag as dyld's allocator.
    if (call(-15, task, (word)&base, page * 2 + 1, page - 1, (60ul << 24) | 1, 3)) return 1;
    if (base <= (1ul << 32) || base % page) return 2;
    volatile char *p = (volatile char *)base;
    if (p[0] || p[3 * page - 1]) return 3;
    // The same unaligned 64-bit transfer uses the inline TLB hit path
    // inside a page and the helper across a boundary. Check the bytes
    // independently so identical load/store address errors cannot cancel.
    struct __attribute__((packed)) Cell { word value; };
    for (word offset = page - 19; offset <= page - 3; offset += 16) {
        volatile struct Cell *cell = (volatile struct Cell *)(base + offset);
        cell->value = 0x8877665544332211ul;
        if (p[offset] != 0x11 || (unsigned char)p[offset + 7] != 0x88) return 36;
        p[offset + 3] = 0x42;
        if (cell->value != 0x8877665542332211ul) return 37;
    }
    p[0] = 'M';
    p[page] = 'V';
    p[2 * page] = 'M';
    word fixed = base;
    if (call(-10, task, (word)&fixed, page, 0, 0, 0) != 3 || fixed != base || p[0] != 'M') return 4;
    if (call(-14, task, base + page + 1, 1, 1, 1, 0)) return 5;
    if (call(74, base + page, page, 3, 0, 0, 0) != -13) return 6;
    if (call(-14, task, base, page * 2, 0, 3, 0) != 2) return 7;
    if (argc > 1 && argv[1][0] == 'w') p[page] = 0;
    if (output(1, (void*)base, 1) != 1 || output(1, (void*)(base + page), 1) != 1) return 8;
    if (call(73, base + page, page, 0, 0, 0, 0)) return 9;
    if (call(-14, task, base, 2 * page, 0, 0, 0) != 1) return 10;
    p[0] = 'x'; // Failed protect must not have changed the first page.
    if (output(1, (void*)(base + 2 * page), 1) != 1) return 11;
    if (call(-12, task, base + 1, 2 * page, 0, 0, 0)) return 12;
    if (output(1, (void*)base, 1) != -14 || output(1, (void*)(base + 2 * page), 1) != -14) return 13;
    if (call(-10, task, (word)&fixed, page, 0, 0, 0) || fixed != base || p[0]) return 14;
    if (call(-10, task, 0, page, 1, 0, 0) != 1) return 15;
    if (call(-10, task + 1, (word)&fixed, page, 1, 0, 0) != 4) return 16;
    if (call(-15, task, (word)&fixed, page, -1, 1, 3) != 3 || fixed != base) return 17;
    if (call(-15, task, (word)&fixed, page, 65535, (2ul << 24) | 1, 0) || fixed % 65536) return 18;
    if (call(74, fixed, page, 3, 0, 0, 0) || call(-12, task, fixed, page, 0, 0, 0)) return 19;
    unsigned state = 1;
    if (call(-11, task, base, 1, (word)&state, 0, 0) != 4) return 20;
    word buffer = 0;
    if (call(-10, task, (word)&buffer, 2 * page, 3, 0, 0)) return 21;
    volatile char *bytes = (volatile char *)buffer;
    bytes[0] = 'a';
    bytes[page] = 'b';
    if (call(-11, task, buffer, 0, (word)&state, 0, 0) || state != 0) return 22;
    if (call(-11, task, buffer + page, 1, (word)&state, 0, 0) || state != 1 || bytes[0] != 'a') return 23;
    state = 2;
    if (call(-11, task, buffer, 0, (word)&state, 0, 0) || state != 1 || bytes[0] || bytes[page]) return 24;
    state = 0;
    if (call(-11, task, buffer, 0, (word)&state, 0, 0) || state != 2) return 25;
    if (call(-12, task, buffer, 2 * page, 0, 0, 0)) return 26;
    return 0;
}
