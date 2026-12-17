#include "calls.h"

enum {
    compare = 1, unfair = 2, compare64 = 5, no_errno = 0x01000000,
    wait_op = 515, wake_op = 516, wait2_op = 544,
    no_entry = 2, timed_out = 60
};
static unsigned narrow, operation;
static word wide;
static _Atomic unsigned phase;
static long result;

// calls.h folds errors into negative results. Inspect carry separately to
// distinguish ULF_NO_ERRNO from an ordinary Darwin syscall error.
static int wake_empty(unsigned flags) {
    register word x0 __asm__("x0") = compare | flags;
    register word x1 __asm__("x1") = (word)&narrow;
    register word x2 __asm__("x2") = 0;
    register word x16 __asm__("x16") = wake_op;
    word error;
    __asm__ volatile("svc #0x80\n cset %1, cs"
        : "+r"(x0), "=r"(error) : "r"(x1), "r"(x2), "r"(x16) : "cc", "memory");
    return flags ? !error && (int)x0 == -no_entry : error && x0 == no_entry;
}

static void worker(void) {
    unsigned op = operation;
    word address = op == compare64 ? (word)&wide : (word)&narrow;
    word expected = op == compare64 ? wide : narrow;
    phase = 1;
    result = call(op == compare ? wait_op : wait2_op, op | no_errno, address, expected, 0, 0, 0);
    phase = 2;
    call(368, 4, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static int check_wait(unsigned op, word owner) {
    operation = op;
    if (op == compare64) wide = 0x1234567800000007ul;
    else narrow = op == unfair ? (unsigned)owner & ~1u : 7;
    phase = 0;
    if (call(368, 0x20, 0, 1, 0x8ff, 0, 0) || phase != 1) return 1;
    word address = op == compare64 ? (word)&wide : (word)&narrow;
    if (op == compare64) wide = 0;
    else narrow = 0;
    if (call(wake_op, op, address, 0, 0, 0, 0)) return 2;
    for (unsigned i = 0; i < 100000 && phase == 1; ++i) { }
    if (phase != 2 || result != 0) return 3;
    return 0;
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    word owner = call(-27, 0, 0, 0, 0, 0, 0);
    if (!owner || call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    if (!wake_empty(0) || !wake_empty(no_errno)) return 3;
    if (call(wait_op, compare, (word)&narrow, 1, 1000, 0, 0)) return 4;
    // A difference in only the upper half must prevent a 64-bit wait.
    if (call(wait2_op, compare64, (word)&wide, 1ul << 32, 1000000, 0, 0)) return 5;
    int error = check_wait(compare, owner);
    if (error) return 10 + error;
    error = check_wait(unfair, owner);
    if (error) return 20 + error;
    error = check_wait(compare64, owner);
    if (error) return 30 + error;
    // Legacy wait takes microseconds, wait2 takes nanoseconds.
    if (call(wait_op, compare, (word)&narrow, 0, 1000, 0, 0) != -timed_out) return 6;
    if ((int)call(wait2_op, compare | no_errno, (word)&narrow, 0, 1000000, 0, 0) != -timed_out) return 7;
    if (!wake_empty(0)) return 8;
    return 0;
}
