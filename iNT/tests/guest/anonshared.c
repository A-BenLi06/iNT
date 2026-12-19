#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

int main(void) {
    const word page = 16384, size = 2 * page;
    const word flags = 0x41001; // MAP_UNIX03 | MAP_ANON | MAP_SHARED
    const word imageIO = 0x46000002; // VM_MEMORY_IMAGEIO | VM_FLAGS_PURGABLE
    word task = call(-28, 0, 0, 0, 0, 0, 0);
    long a = call(197, 0, size, 3, flags, imageIO, 0);
    CHECK(a > 0 && !(a % page));
    volatile char *bytes = (volatile char *)a;
    CHECK(!bytes[0] && !bytes[size - 1]);
    bytes[0] = 'A';
    bytes[size - 1] = 'B';
    long b = call(197, 0, size, 1, flags, -1, 0);
    CHECK(b > 0 && !(b % page) && b != a);
    volatile char *other = (volatile char *)b;
    CHECK(!other[0] && !other[size - 1]);
    CHECK(!call(74, b, size, 3, 0, 0, 0));
    other[0] = 'C';

    // The entire tagged object shares one purge state. The -1 sentinel
    // contains all flag bits but must never create a purgeable object.
    unsigned state = 1;
    CHECK(!call(-11, task, a, 0, (word)&state, 0, 0) && state == 0);
    CHECK(!call(-11, task, a + page, 1, (word)&state, 0, 0) && state == 1);
    CHECK(bytes[0] == 'A' && bytes[size - 1] == 'B');
    state = 2;
    CHECK(!call(-11, task, a + page, 0, (word)&state, 0, 0) && state == 1);
    CHECK(!bytes[0] && !bytes[size - 1] && other[0] == 'C');
    CHECK(call(-11, task, b, 1, (word)&state, 0, 0) == 4);
    CHECK(call(74, b, size, 5, 0, 0, 0) == -13);
    CHECK(call(197, 0, size, 5, flags, imageIO, 0) == -13);
    CHECK(call(197, 0, size, 3, flags | 2, imageIO, 0) == -22);
    CHECK(call(197, 0, size, 3, flags, imageIO | 1, 0) == -22);
    CHECK(call(197, 0, size, 3, flags, imageIO, page) == -22);
    CHECK(!call(73, a, size, 0, 0, 0, 0));
    CHECK(!call(73, b, size, 0, 0, 0, 0));
    output(1, "anon shared ok\n", 15);
    return 0;
}
