#include "calls.h"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
enum {
    page = 16384, words = page / sizeof(word), private_anonymous = 0x1002,
    madv_zero = 11, eperm = 1, einval = 22
};

static long advise(word address, word length, int behavior) {
    return call(75, address, length, behavior, 0, 0, 0);
}

static void fill(volatile word *p, word value) {
    for (word i = 0; i < words; ++i) p[i] = value;
}

static int matches(const volatile word *p, word value) {
    for (word i = 0; i < words; ++i) if (p[i] != value) return 0;
    return 1;
}

int main(void) {
    long mapping = call(197, 0, 4 * page, 3, private_anonymous, -1, 0);
    CHECK(mapping > 0 && !(mapping % page));
    word base = mapping, boundary = base + 2 * page;
    volatile word *data = (volatile word *)base;
    volatile word *left = data + words, *right = left + words;
    const word pattern = 0x123456789abcdef0UL;
    fill(data, pattern);
    fill(left, ~pattern);
    fill(right, pattern);
    fill(right + words, ~pattern);

    // The two-byte range touches two whole Darwin pages, not just the
    // corresponding smaller host pages. Neither neighbouring page changes.
    CHECK(advise(boundary - 1, 2, madv_zero) == 0);
    CHECK(matches(left, 0) && matches(right, 0));
    CHECK(matches(data, pattern) && matches(right + words, ~pattern));

    // Check the entire range before discarding any of it. The first page
    // stays writable and intact if the second is protected or missing.
    fill(left, ~pattern);
    fill(right, pattern);
    CHECK(call(74, boundary, page, 1, 0, 0, 0) == 0);
    CHECK(advise(boundary - 1, 2, madv_zero) == -eperm);
    CHECK(matches(left, ~pattern) && matches(right, pattern));
    CHECK(call(74, boundary, page, 0, 0, 0, 0) == 0);
    CHECK(advise(boundary, page, madv_zero) == -eperm);
    CHECK(call(73, boundary, page, 0, 0, 0, 0) == 0);
    CHECK(advise(boundary - 1, 2, madv_zero) == -einval);
    CHECK(matches(left, ~pattern));
    CHECK(advise(~(word)0 - 1, 4, madv_zero) == -einval);
    CHECK(advise(base, page, -1) == -einval);

    // FREE and FREE_REUSABLE permit discard. Only a fresh write after
    // FREE_REUSE must be visible, regardless of memory pressure.
    static const int hints[] = {0, 1, 2, 3, 4, 5, 7, 8};
    for (word i = 0; i < sizeof hints / sizeof hints[0]; ++i)
        CHECK(advise(base + page, page, hints[i]) == 0);
    fill(left, pattern);
    CHECK(matches(left, pattern) && matches(data, pattern) && matches(right + words, ~pattern));
    CHECK(call(73, base, 2 * page, 0, 0, 0, 0) == 0);
    CHECK(call(73, boundary + page, page, 0, 0, 0, 0) == 0);
    static const char ok[] = "madvise ok\n";
    CHECK(output(1, ok, sizeof ok - 1) == sizeof ok - 1);
    return 0;
}
