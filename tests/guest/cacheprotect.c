#include "calls.h"

int main(void) {
    const word page = 16384, copyRW = 0x13;
    word base = 0;
    if (call(294, (word)&base, 0, 0, 0, 0, 0) || !base) return 1;
    word task = call(-28, 0, 0, 0, 0, 0, 0);
    word first = base + page, end = base + *(volatile word *)(base + 0xe8);
    volatile word *resident = (volatile word *)first;
    volatile char *last = (volatile char *)(end - page);
    // Mix a resident page with a much larger range of pages yet to fault in.
    if (end - first <= (256ul << 20) || *resident) return 2;
    if (call(-14, task, first, end - first, 0, copyRW, 0)) return 3;
    *resident = 42;
    if (*last != 'l') return 4;
    *last = 'L';
    if (*resident != 42 || *last != 'L') return 5;

    // Regranting write access must fail both before and after the read.
    // shared_region_check_np also tries a real copyout, returning EFAULT.
    word limited = end - 3 * page;
    if (call(-14, task, limited, page, 1, 1, 0)) return 6;
    for (int pass = 0; pass < 2; ++pass) {
        if (call(-14, task, limited, page, 0, copyRW, 0) != 2) return 7;
        if (call(294, limited, 0, 0, 0, 0, 0) != -14) return 8;
        if (*(volatile word *)limited) return 9;
    }

    // A trailing hole must leave both a cold page and a resident page writable.
    word cold = end - 2 * page;
    if (call(-14, task, cold, 3 * page, 0, 1, 0) != 1) return 10;
    *(volatile word *)cold = 73;
    *last = '!';
    if (*(volatile word *)cold != 73 || *last != '!') return 11;
    return 0;
}
