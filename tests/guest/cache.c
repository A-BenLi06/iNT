#include "calls.h"

int main(int argc, char **argv) {
    word base = 0;
    if (call(294, (word)&base, 0, 0, 0, 0, 0) || !base) return 1;
    if (call(294, 0, 0, 0, 0, 0, 0) != -14) return 2;
    if (call(294, -1, 0, 0, 0, 0, 0)) return 3;
    if (output(1, (const void *)base, 7) != 7) return 4;
    const word page = 16384;
    volatile word *data = (volatile word *)(base + 2 * page);
    if (data[0] != base + 128 || data[1] != base + 64) return 5;
    if (argc > 1 && argv[1][0] == 'w') *(volatile char *)base = 0;
    if (argc > 1 && argv[1][0] == 'p') {
        volatile word *slots = (volatile word *)(base + 3 * page);
        word modifier = (word)slots | (0x1357ul << 48);
        word code = slots[0], wrong = code, wrong2 = code, value = slots[1];
        __asm__ volatile(".arch_extension pauth\n autia %0, %1" : "+r"(code) : "r"(modifier));
        __asm__ volatile(".arch_extension pauth\n autda %0, %1" : "+r"(value) : "r"(0x2468ul));
        __asm__ volatile(".arch_extension pauth\n autia %0, %1" : "+r"(wrong) : "r"(modifier + 8));
        __asm__ volatile(".arch_extension pauth\n autia %0, %1" : "+r"(wrong2) : "r"(modifier + 16));
        if (code != base + 128 || value != base + 64) return 7;
        if (wrong == code && wrong2 == code) return 8;
    }
    data[1] = 73;
    if (data[1] != 73) return 6;
    return 0;
}
