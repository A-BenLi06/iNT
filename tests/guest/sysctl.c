#include "calls.h"

#define named(key, dst, len) call(274, (word)(key), sizeof(key) - 1, (word)(dst), (word)(len), 0, 0)
#define oid_for(key) call(202, (word)lookup, 2, (word)oid, (word)&n, (word)(key), sizeof(key))
#define query(words, dst) call(202, (word)oid, words, (word)(dst), (word)&n, 0, 0)

static int arm64_machine(const unsigned char* s, word n) {
    const char expected[] = "arm64";
    if (n != sizeof expected) return 0;
    for (word i = 0; i < n; ++i)
        if (s[i] != expected[i]) return 0;
    return 1;
}

int main(void) {
    unsigned lookup[2] = {0, 3}, oid[2] = {0};
    word n = 0, value = 0;
    const volatile unsigned char *page = (const volatile unsigned char*)0xfffffc000ul;
    if (named("hw.pagesize", 0, &n) || n != 8) return 1;
    if (oid_for("hw.pagesize") || n != 8 || oid[0] != 6 || oid[1] != 7) return 2;
    n = 4;
    if (query(2, &value) || value != (1ul << page[0x25]) || n != 4) return 3;
    n = 2;
    if (oid_for("hw.memsize") != -12 || n != 8 || oid[1] != 7) return 4;
    if (oid_for("hw.memsize") || query(2, &value) || value != *(const volatile word*)(page + 0x38)) return 5;
    if (oid_for("hw.tbfrequency") || n != 4) return 6;
    n = 8;
    if (query(1, &value) || value != 24000000) return 7;
    if (named("hw.ncpu", &value, &n) || value != page[0x34] || n != 4) return 8;
    if (named("hw.ncpu", 1, &n) != -14 || named("hw.unknown", &value, &n) != -2) return 9;
    if (call(274, (word)"hw.ncpu", 7, 0, 0, (word)&value, 4) != -1) return 10;
    unsigned char caps[16];
    n = sizeof caps;
    if (named("hw.optional.arm.caps", caps, &n) || n != 10 || !(caps[6] & 2)) return 11;
    if (named("hw.optional.arm.FEAT_PAuth", &value, &n) || value != ((caps[2] >> 3) & 1)) return 12;
    if (value != ((*(const volatile word*)(page + 0x10) >> 51) & 1)) return 13;
    n = 3;
    if (named("kern.ostype", caps, &n) != -12 || n != 3 || caps[0] != 'D' || caps[2] != 'r') return 14;
    n = sizeof caps;
    if (named("kern.ostype", caps, &n) || n != 7 || caps[6]) return 15;
    if (named("hw.machine", 0, &n) || n != 6) return 16;
    n = sizeof oid;
    if (oid_for("hw.machine") || n != 8 || oid[0] != 6 || oid[1] != 1) return 17;
    if (query(2, caps) || !arm64_machine(caps, n)) return 18;
    n = sizeof caps;
    if (named("hw.machine", caps, &n) || !arm64_machine(caps, n)) return 19;
    if (call(274, (word)"hw.machine", 10, 0, 0, (word)"other", 5) != -1) return 20;
    return 0;
}
