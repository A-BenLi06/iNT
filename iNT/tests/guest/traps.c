// Compare an adjacent immediate branch against the register form. Check
// the flags again at the destination on both the taken and untaken paths.
#define BRANCH(reg, cond) do { \
    u64 branch, again, reference; \
    __asm__ volatile("cmp " reg "3, #1\nb." #cond " 1f\n" \
                     "mov %0, #0\nb 2f\n1: mov %0, #1\n" \
                     "2: cset %w1, " #cond "\n" \
                     "cmp " reg "3, " reg "4\ncset %w2, " #cond \
                     : "=&r"(branch), "=&r"(again), "=r"(reference) \
                     : "r"(x), "r"(1ULL) : "cc"); \
    if (branch != reference || again != reference) return __LINE__; \
} while (0)
#define BOTH(cond) do { BRANCH("%", cond); BRANCH("%w", cond); } while (0)

// Read all flags before the compiler can insert a comparison. W writes
// must discard the high half even when the immediate is zero.
static int immediate_flags(void) {
    typedef unsigned long long u64;
    const u64 inputs[] = {0, 1, 2, 0x80000000, 1ULL << 32, 1ULL << 63, ~0ULL};
    for (unsigned i = 0; i < sizeof inputs / sizeof *inputs; ++i) {
        u64 x = inputs[i], w = (unsigned)x, value, flags;
        unsigned nz64 = x >> 63 ? 8 : x ? 0 : 4;
        unsigned nz32 = w >> 31 ? 8 : w ? 0 : 4;
        __asm__ volatile("subs %0, %2, #0\nmrs %1, nzcv"
                         : "=r"(value), "=r"(flags) : "r"(x) : "cc");
        if (value != x || flags >> 28 != (nz64 | 2)) return 1;
        __asm__ volatile("adds %0, %2, #0\nmrs %1, nzcv"
                         : "=r"(value), "=r"(flags) : "r"(x) : "cc");
        if (value != x || flags >> 28 != nz64) return 2;
        __asm__ volatile("subs %w0, %w2, #0\nmrs %1, nzcv"
                         : "=r"(value), "=r"(flags) : "r"(x) : "cc");
        if (value != w || flags >> 28 != (nz32 | 2)) return 3;
        __asm__ volatile("adds %w0, %w2, #0\nmrs %1, nzcv"
                         : "=r"(value), "=r"(flags) : "r"(x) : "cc");
        if (value != w || flags >> 28 != nz32) return 4;
        __asm__ volatile("cmp %1, #0\ncset %w0, le"
                         : "=r"(value) : "r"(x) : "cc");
        if (value != (nz64 != 0)) return 5;
        // A non-flag-setting instruction can replace the compared register.
        // The delayed branch must use the original flags.
        value = x;
        __asm__ volatile("cmp %0, #1\nmov %0, #0\nb.ne 1f\nmov %0, #1\n1:"
                         : "+r"(value) : : "cc");
        if (value != (x == 1)) return 6;
        BOTH(eq); BOTH(ne); BOTH(hs); BOTH(lo); BOTH(hi);
        BOTH(ls); BOTH(ge); BOTH(lt); BOTH(gt); BOTH(le);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && argv[1][0] == 'z') return immediate_flags();
    if (argc > 1 && argv[1][0] == 's') __asm__ volatile("svc #0");
    for (;;) __asm__ volatile("nop");
}
