#include "../guest/calls.h"

// A system process must be able to hold multiple arenas while dyld and
// the frameworks are live. Check both ends without touching every page.
int main(void) {
    const word arena = 128ul << 20;
    word memory = 0, size = sizeof memory;
    if (call(274, (word)"hw.memsize", 10, (word)&memory, (word)&size, 0, 0) ||
        size != sizeof memory || memory <= 2 * arena) return 1;
    if (memory != *(const volatile word *)(0xfffffc000ul + 0x38)) return 2;
    long first = call(197, 0, arena, 3, 0x41002, -1, 0);
    long second = call(197, 0, arena, 3, 0x41002, -1, 0);
    if (first <= 0 || second <= 0 || first == second) return 3;
    volatile char *a = (volatile char *)first, *b = (volatile char *)second;
    a[arena - 1] = 'A';
    b[0] = 'B';
    if (a[0] || b[arena - 1] || b[0] != 'B' || a[arena - 1] != 'A') return 4;
    if (call(197, 0, 2 * arena + 1, 3, 0x41002, -1, 0) != -22) return 5;
    if (call(73, first, arena, 0, 0, 0, 0) || b[0] != 'B' ||
        call(73, second, arena, 0, 0, 0, 0)) return 6;
    return 0;
}
