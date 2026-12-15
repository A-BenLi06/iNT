#include "calls.h"

int main(void) {
    word base = 0;
    if (call(294, (word)&base, 0, 0, 0, 0, 0) || !base) return 1;
    if (output(1, (const void *)base, 7) != 7) return 2;
    const char *loader = "/usr/lib/dyld";
    if (call(5, (word)loader, 1, 0, 0, 0, 0) != -30) return 3;
    if (call(5, (word)"/usr/../../outside", 0, 0, 0, 0, 0) != -13) return 4;
    if (call(5, (word)"/usr/lib/missing", 0, 0, 0, 0, 0) != -2) return 5;
    long fd = call(5, (word)loader, 0, 0, 0, 0, 0);
    if (fd < 3) return 6;
    unsigned magic;
    if (call(3, fd, (word)&magic, 4, 0, 0, 0) != 4 || magic != 0xfeedfacf) return 7;
    return call(6, fd, 0, 0, 0, 0, 0);
}
