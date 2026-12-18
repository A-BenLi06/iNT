#include "calls.h"

typedef unsigned u32;
enum {
    page = 16384, anywhere = 1, overwrite = 0x4000, inherit_copy = 1,
    remap_old = 4813, remap_new = 4821, read = 1, rw = 3, rwx = 7,
    invalid_address = 1, protection_failure = 2
};

// MIG uses four-byte alignment even for the 64-bit source and reply addresses.
#pragma pack(push, 4)
typedef struct {
    u32 bits, size, remote, local, voucher, id;
    u32 descriptors, source_task, reserved, disposition;
    u32 ndr[2];
    word target, length, mask;
    u32 flags;
    word source;
    u32 copy;
    union {
        u32 inheritance;
        struct { u32 current, maximum, inheritance; } modern;
    } args;
} Request;
typedef struct {
    u32 bits, size, remote, local, voucher, id, ndr[2], code;
    word target;
    u32 current, maximum;
} Reply;
#pragma pack(pop)
_Static_assert(sizeof(Request) == 100 && sizeof(Reply) == 52, "mach_vm_remap MIG layout");

static u32 task, port;
static union { Request request; Reply reply; } message;

static u32 map_range(u32 id, word target, word source, word length, u32 flags, u32 current, u32 maximum, u32 copy) {
    u32 size = id == remap_new ? sizeof(Request) : sizeof(Request) - 8;
    message.request = (Request){
        .bits = 0x80000000u | 19 | (21 << 8), .size = size, .remote = task, .local = port, .id = id,
        .descriptors = 1, .source_task = task, .disposition = 19 << 16, .ndr = {0, 1},
        .target = target, .length = length, .flags = flags, .source = source, .copy = copy,
        .args.modern = {current, maximum, inherit_copy}
    };
    if (id == remap_old) message.request.args.inheritance = inherit_copy;
    if (call(-31, (word)&message, 3, size, sizeof message, port, 0)) return ~0u;
    Reply *r = &message.reply;
    if (r->id != id + 100 || r->local != port || r->size != (r->code ? 36 : sizeof *r)) return ~0u;
    return r->code;
}

static u32 remap(u32 id, word target, word source, word length, u32 flags, u32 current, u32 maximum) {
    return map_range(id, target, source, length, flags, current, maximum, 1);
}

static int shared_pages(void) {
    // AttributeGraph grows a writable 1 MiB arena by mapping it into the
    // beginning of a new 4 MiB allocation. Preserve the rest of the new area.
    const word size = 64 * page;
    word small = 0, large = 0;
    if (call(-10, task, (word)&small, size, anywhere, 0, 0) ||
        call(-10, task, (word)&large, 4 * size, anywhere, 0, 0)) return 17;
    volatile unsigned char *a = (volatile unsigned char *)small;
    volatile unsigned char *b = (volatile unsigned char *)large;
    a[0] = 17;
    a[size - 1] = 18;
    b[0] = 19;
    b[size] = 20;
    if (map_range(remap_new, large, small, size, overwrite, rw, rwx, 0) != protection_failure ||
        a[0] != 17 || b[0] != 19) return 18;
    if (map_range(remap_old, large, small, size, overwrite, 0, 0, 0) ||
        message.reply.target != large || message.reply.current != rw || message.reply.maximum != rw ||
        b[0] != 17 || b[size - 1] != 18 || b[size] != 20) return 19;
    b[0] = 21;
    a[size - 1] = 22;
    if (a[0] != 21 || b[size - 1] != 22) return 20;

    // Share an unaligned slice across two pages through a second alias.
    if (map_range(remap_new, 0, large + page - 3, 8, anywhere, read, rw, 0)) return 21;
    word third = message.reply.target;
    volatile unsigned char *c = (volatile unsigned char *)third;
    if (third % page != page - 3 || message.reply.current != read || message.reply.maximum != rw) return 22;
    a[page - 3] = 23;
    b[page + 4] = 24;
    if (c[0] != 23 || c[7] != 24 || call(-14, task, third, 8, 0, rw, 0)) return 23;
    c[7] = 25;
    if (a[page + 4] != 25 || b[page + 4] != 25) return 24;
    if (call(-12, task, small, size, 0, 0, 0) || call(-12, task, large, page, 0, 0, 0)) return 25;
    c[7] = 26;
    if (c[0] != 23 || b[page + 4] != 26 || b[size - 1] != 22 || b[size] != 20) return 26;
    if (call(-12, task, third, 8, 0, 0, 0) || b[page + 4] != 26) return 27;
    if (call(-12, task, large + page, 4 * size - page, 0, 0, 0)) return 28;
    return 0;
}

// Each function starts at the last instruction of a page and returns
// the sum of two consecutive page numbers. Both fetches must see the
// replacement code when we slide the source by one page.
extern const char stubs[] __attribute__((visibility("hidden")));
__asm__(".text\n"
        ".p2align 14\n"
        "_stubs:\n"
        ".set n, 1\n"
        ".rept 258\n"
        "add w0, w0, #n\n"
        "ret\n"
        ".rept 8\n"
        "mov w0, #n\n"
        "ret\n"
        ".endr\n"
        ".space 16308\n"
        "mov w0, #n\n"
        ".set n, n + 1\n"
        ".endr\n");

static int executable_pages(void) {
    const word size = 257 * page;
    word target = 0;
    for (u32 pass = 0; pass < 3; ++pass) {
        word slide = pass & 1;
        if (remap(remap_old, target, (word)stubs + slide * page, size,
                  pass ? overwrite : anywhere, 0, 0)) return 29;
        if (!pass) target = message.reply.target;
        if (!target || message.reply.target != target || message.reply.current != 5) return 30;
        // Toggle bits 18 and 3 together to collide in the folded A64
        // jump cache. Keep both entries live across the next overwrite.
        word a = target + 16 * page + 16;
        word b = a ^ ((1u << 18) | 8);
        for (u32 lap = 0; lap < 4; ++lap) {
            u32 (*first)(void) = (void *)a;
            u32 (*second)(void) = (void *)b;
            if (first() != 17 + slide || second() != (b - target) / page + slide + 1)
                return 37 + pass;
        }
        // These two pages collide in the initial 256-slot software TLB.
        // Vary the entry PC so a cached translation cannot mask a stale
        // victim slot or loss of the offset within the page.
        for (word offset = 8; offset <= 64; offset += 8) {
            for (word i = 0; i <= 256; i += 256) {
                u32 (*fn)(void) = (void *)(target + i * page + offset);
                if (fn() != i + slide + 1) return 34 + pass;
            }
        }
        for (u32 lap = 0; lap < 2; ++lap) {
            for (word i = 1; i <= 256; ++i) {
                u32 (*fn)(void) = (void *)(target + i * page - 4);
                if (fn() != 2 * (i + slide) + 1) return 31 + pass;
            }
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    port = call(-26, 0, 0, 0, 0, 0, 0);
    if (argc > 1 && argv[1][0] == 'x') return executable_pages();
    word base = 0;
    if (!task || !port || call(-10, task, (word)&base, 2 * page, anywhere, 0, 0)) return 1;
    volatile unsigned char *src = (volatile unsigned char *)base;
    src[0] = 12;
    src[page - 3] = 23;
    src[page + 4] = 34;

    if (remap(remap_old, 0, base, 2 * page, anywhere, 0, 0)) return 2;
    word target = message.reply.target;
    if (!target || target == base || target % page ||
        message.reply.current != rw || message.reply.maximum != rw) return 3;
    volatile unsigned char *dst = (volatile unsigned char *)target;
    if (dst[0] != 12 || dst[page + 4] != 34) return 4;
    src[0] = 45;
    dst[page + 4] = 56;
    if (dst[0] != 12 || src[page + 4] != 34) return 5;

    // remap_new implies VM_FLAGS_RETURN_DATA_ADDR. Eight bytes straddle two pages.
    if (remap(remap_new, 0, base + page - 3, 8, anywhere, read, rw)) return 6;
    word address = message.reply.target;
    if (address % page != page - 3 || message.reply.current != read || message.reply.maximum != rw)
        return 7;
    volatile unsigned char *data = (volatile unsigned char *)address;
    if (data[0] != 23 || data[7] != 34) return 8;
    if (call(-14, task, address, 8, 0, rw, 0)) return 9;
    data[0] = 67;
    if (src[page - 3] != 23 || call(-12, task, address, 8, 0, 0, 0)) return 10;

    // Legacy remap reports the intersection of the source page protections.
    if (call(-14, task, base + page, page, 1, read, 0)) return 11;
    if (remap(remap_old, 0, base, 2 * page, anywhere, 0, 0) ||
        message.reply.current != read || message.reply.maximum != read) return 12;
    if (call(-12, task, message.reply.target, 2 * page, 0, 0, 0)) return 13;

    // Failed fixed replacements must preserve both pages of the original target.
    if (remap(remap_new, target, base, page, overwrite, rw, rwx) != protection_failure ||
        dst[0] != 12 || dst[page + 4] != 56) return 14;
    if (call(-12, task, base + page, page, 0, 0, 0)) return 15;
    if (remap(remap_old, target, base, 2 * page, overwrite, 0, 0) != invalid_address ||
        dst[0] != 12 || dst[page + 4] != 56) return 16;
    return shared_pages();
}
