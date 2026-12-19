#include "calls.h"

int main(int argc, char **argv) {
    word base = 0;
    if (call(294, (word)&base, 0, 0, 0, 0, 0) || !base) return 1;
    if (call(294, 0, 0, 0, 0, 0, 0) != -14) return 2;
    if (call(294, -1, 0, 0, 0, 0, 0)) return 3;
    if (output(1, (const void *)base, 7) != 7) return 4;
    const word page = 16384;
    if (argc > 1 && argv[1][0] == 'x') {
        // A direct branch into a second executable cache page. Warm both
        // translation blocks, revoke the destination, then take it again.
        int (*volatile branch)(void) = (int (*)(void))(base + 0x1000);
        for (int i = 0; i < 8; ++i)
            if (branch() != 42) return 33;
        word task = call(-28, 0, 0, 0, 0, 0, 0);
        if (call(-14, task, base + page, page, 0, 1, 0)) return 34;
        if (output(1, "revoked", 7) != 7) return 35;
        return branch();
    }
    volatile word *data = (volatile word *)(base + 2 * page);
    if (data[0] != base + 128 || data[1] != base + 64) return 5;
    word tag = 0x8000000000000000ul;
    if (*(volatile word *)((word)data | tag) != base + 128) return 15;
    volatile word sample = 0;
    *(volatile word *)((word)&sample | tag) = 23;
    if (sample != 23) return 16;
    if (argc > 1 && (argv[1][0] == 'a' || argv[1][0] == 'u')) {
        long allocation = call(197, 0, page, 3, 0x1002, -1, 0);
        if (allocation <= 0) return 18;
        volatile word *normal = (volatile word *)allocation;
        volatile word *tagged = (volatile word *)((word)allocation | tag);
        *normal = 42;
        *tagged += 1;
        if (*normal != 43 || *tagged != 43) return 19;
        if (argv[1][0] == 'a') {
            if (call(74, allocation, page, 1, 0, 0, 0)) return 20;
            if (*normal != 43) return 21;
            *tagged = 44;
        } else {
            if (call(73, allocation, page, 0, 0, 0, 0)) return 22;
            return *tagged;
        }
    }
    if (argc > 1 && argv[1][0] == 'h') return *(volatile char *)(base + 11 * page);
    if (argc > 1 && argv[1][0] == 't') *(volatile char *)(base | tag) = 0;
    if (argc > 1 && argv[1][0] == 'r') {
        word task = call(-28, 0, 0, 0, 0, 0, 0);
        data[0] = 13;
        if (call(-14, task, (word)data, page, 0, 1, 0)) return 17;
        data[0] = 14;
    }
    if (argc > 1 && argv[1][0] == 'w') *(volatile char *)base = 0;
    if (argc > 1 && argv[1][0] == 'd') {
        word offset = *(volatile word *)(base + 0x1f0);
        const volatile char *region = (const volatile char *)(base + offset);
        if (region[13] != 'v' || region[14] != '3') return 9;
        unsigned path = *(const volatile unsigned *)(region + 36);
        if (region[path] != '/' || region[path+1] != 'd') return 10;
        word task = call(-28, 0, 0, 0, 0, 0, 0);
        if (call(-14, task, (word)region, page, 0, 0x13, 0) != 2) return 11;
        if (call(-14, task, base, page, 0, 0x13, 0) != 2) return 12;
        if (call(-14, task, base + page, page, 0, 0x13, 0)) return 13;
        *(volatile char *)(base + page) = 1;
        if (call(-14, task, base + page, page, 0, 1, 0)) return 14;
    }
    if (argc > 1 && argv[1][0] == 'p') {
        volatile word *slots = (volatile word *)(base + 3 * page);
        word modifier = (word)slots | (0x1357ul << 48);
        word code = slots[0], wrong = code, wrong2 = code, value = slots[1];
        // Same canonical address, modifier and key. A memo hit still has
        // to reject a changed signature, then accept the intact pointer.
        word altered = code ^ (1ul << 52), again = code;
        __asm__ volatile(".arch_extension pauth\n autia %0, %1" : "+r"(code) : "r"(modifier));
        __asm__ volatile(".arch_extension pauth\n autia %0, %1" : "+r"(altered) : "r"(modifier));
        __asm__ volatile(".arch_extension pauth\n autia %0, %1" : "+r"(again) : "r"(modifier));
        if (altered == code || again != code) return 32;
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
