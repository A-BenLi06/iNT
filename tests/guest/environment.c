#include "calls.h"

int main(int argc, char **argv) {
    const word pages[] = {0xfffffc000ul, 0xfffff4000ul};
    for (unsigned i = 0; i < 2; ++i) {
        const volatile unsigned char *p = (const volatile unsigned char *)pages[i];
        if (p[0] != 'c' || p[0x1e] != 3 || p[0x25] != 14 || p[0x37] != 14) return 1;
        if (!p[0x34] || !(p[0x20] & 0x80) || !*(const volatile word *)(p + 0x38)) return 2;
    }
    if (argc > 1) *(volatile char *)pages[argv[1][0] == 'r'] = 0;
    unsigned scale[2];
    if (call(-89, (word)scale, 0, 0, 0, 0, 0) || scale[0] != 125 || scale[1] != 3) return 3;
    if (call(-89, pages[0], 0, 0, 0, 0, 0) != 1) return 4;
    word first = call(-3, 0, 0, 0, 0, 0, 0), tv[2], stamp;
    if (call(116, (word)tv, 0, (word)&stamp, 0, 0, 0)) return 5;
    word last = call(-4, 0, 0, 0, 0, 0, 0);
    if (stamp < first || last < stamp || tv[1] >= 1000000) return 6;
    word epoch = *(volatile word *)(pages[0] + 0xa0);
    long delta = (long)(tv[0] * 1000000 + tv[1] - epoch - stamp / 24);
    if (delta < -1000000 || delta > 1000000) return 7;
    if (call(116, pages[0], 0, 0, 0, 0, 0) != -14) return 8;
    if (call(372, 0, 0, 0, 0, 0, 0) <= 0) return 9;
    for (word i = 0; i < 2; ++i) {
        word expected = (word)&tv[i];
        call(0x80000000, expected, 0, 0, 2, 0, 0);
        word actual;
        __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(actual));
        if (actual != expected || (word)call(0x80000000, 0, 0, 0, 3, 0, 0) != expected) return 10;
    }
    return 0;
}
