#include "calls.h"

enum { page = 16384 };

// Mach VM flags from XNU vm_statistics.h. Keep the address in/out parameter
// off the mapping itself. A fixed request must never relocate it.
static long permanent(word task, word address, word size) {
    enum { vm_flags_permanent = 0x80, vm_flags_overwrite = 0x4000 };
    word target = address;
    long kr = call(-15, task, (word)&target, size, page - 1, vm_flags_permanent | vm_flags_overwrite, 3);
    return target == address ? kr : -1;
}

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)
static int test_permanent(word task, word base) {
    // The synthetic cache contains an R header, two RW pages, one RX
    // page and two more RW pages followed by a hole.
    word data = base + page, code = data + 2 * page, tail = code + page;
    volatile unsigned char *marker = (volatile unsigned char *)tail;
    CHECK(marker[0] == 'a');
    marker[0] = 'A';
    CHECK(permanent(task, tail, 3 * page) > 0);
    CHECK(marker[0] == 'A' && marker[page] == 'b');
    marker[page] = 'B';
    CHECK(permanent(task, base, page) == 2);
    CHECK(permanent(task, code, page) == 2);
    CHECK(*(volatile char *)base == 'd' && *(volatile char *)code == 'x');

    // Replace a dirty resident page and an untouched non-zero page.
    volatile word *words = (volatile word *)data;
    CHECK(words[0] != 0);
    words[0] = 17;
    CHECK(permanent(task, data, 2 * page) == 0);
    for (word i = 0; i < 2 * page / sizeof(word); ++i) CHECK(words[i] == 0);
    words[0] = 31;
    words[page / sizeof(word)] = 47;
    CHECK(permanent(task, data, page) == 2);
    CHECK(permanent(task, data + page, page) == 2);
    CHECK(words[0] == 31 && words[page / sizeof(word)] == 47);

    // Lowering max protection also revokes current write access. Neither
    // VM_PROT_COPY nor an explicit max change can restore that access.
    CHECK(call(-14, task, data, page, 1, 1, 0) == 0);
    CHECK(call(294, data, 0, 0, 0, 0, 0) == -14);
    CHECK(call(-14, task, data, page, 0, 0x13, 0) == 2);
    CHECK(call(-14, task, data, page, 1, 3, 0) == 2);
    CHECK(words[0] == 31);
    words[page / sizeof(word)] = 61;
    CHECK(words[page / sizeof(word)] == 61);

    // XNU keeps permanent ranges reserved even when deallocation revokes
    // all access. Check the reservation without reading the revoked page.
    if (!call(-12, task, data + page, page, 0, 0, 0)) {
        CHECK(call(294, data + page, 0, 0, 0, 0, 0) == -14);
        CHECK(call(-14, task, data + page, page, 0, 1, 0) == 2);
    }
    CHECK(permanent(task, data + page, page) == 2);
    CHECK(words[0] == 31 && marker[0] == 'A' && marker[page] == 'B');
    return 0;
}

int main(int argc, char **argv) {
    const word copyRW = 0x13;
    word base = 0;
    if (call(294, (word)&base, 0, 0, 0, 0, 0) || !base) return 1;
    word task = call(-28, 0, 0, 0, 0, 0, 0);
    if (argc > 1 && argv[1][0] == 'p') return test_permanent(task, base);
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

    // Map adjacent virtual pages in reverse order, with a third slot
    // between them. A syscall copyout must respect both pages after
    // repeated and mixed permission changes.
    word boundary = base + 256 * page;
    volatile unsigned *pair = (volatile unsigned *)boundary;
    pair[0] = 17;
    *(volatile word *)(boundary + page) = 23;
    pair[-1] = 19;
    CHECK(call(-14, task, boundary, page, 0, 1, 0) == 0);
    CHECK(call(-14, task, boundary, page, 0, 1, 0) == 0);
    CHECK(call(294, boundary - 4, 0, 0, 0, 0, 0) == -14);
    CHECK(pair[-1] == 19 && pair[0] == 17);
    // The first page already has write access. The second must regain it.
    CHECK(call(-14, task, boundary - page, 2 * page, 0, copyRW, 0) == 0);
    CHECK(call(294, boundary - 4, 0, 0, 0, 0, 0) == 0);
    CHECK(pair[-1] == (unsigned)base && pair[0] == (unsigned)(base >> 32));
    CHECK(*(volatile word *)(boundary + page) == 23 && *resident == 42);

    // Regranting write access must fail both before and after the read.
    // shared_region_check_np also tries a real copyout, returning EFAULT.
    word limited = end - 3 * page;
    CHECK(call(-14, task, limited, page, 0, 1, 0) == 0);
    // Unchanged current rights must not mask a lower maximum.
    if (call(-14, task, limited, page, 1, 1, 0)) return 6;
    CHECK(call(-14, task, limited, page, 1, 1, 0) == 0);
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
