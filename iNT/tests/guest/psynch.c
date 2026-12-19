// Test the syscall contract independently of libpthread's user-space CAS.
#include "calls.h"

enum { mutexwait = 301, mutexdrop = 302, firstfit = 0x20a0, fairshare = 0x2060 };
static word mutex;
static _Atomic unsigned entered, resumed;
static unsigned policy, ticket[2];
static long result[2];

static long wait_for(unsigned generation) {
    return call(mutexwait, (word)&mutex, generation, 0, 0, policy, 0);
}
static long drop(unsigned unlocked) {
    return call(mutexdrop, (word)&mutex, 0x10000000300ul, unlocked, 0, policy | 0x1000, 0);
}
static void worker(void) {
    unsigned i = entered++;
    result[i] = wait_for(ticket[i]);
    resumed |= 1u << i;
    call(516, 1, (word)&resumed, 0, 0, 0, 0);
    call(368, 4, 0, 0, 0, 0, 0);
    __builtin_trap();
}
static int enqueue(unsigned i, unsigned generation) {
    ticket[i] = generation;
    return call(368, 0x20, 0, 1, 0x8ff, 0, 0) || entered != i + 1 || resumed;
}
static int release_one(unsigned unlocked, unsigned expected) {
    unsigned previous = resumed;
    if (drop(unlocked)) return 1;
    // A drop makes the waiter runnable. It need not have run on return.
    if (call(515, 1, (word)&resumed, previous, 1000000, 0, 0) < 0) return 1;
    return resumed != expected;
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0 ||
        call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 1;

    policy = firstfit;
    // Multiple unlocks can reach the kernel before the corresponding waiters.
    if (drop(0x100) || drop(0x200)) return 2;
    if (wait_for(0x202) != 0x203 || wait_for(0x102) != 0x103) return 3;
    // First-fit follows arrival order even when the generations are reversed.
    if (enqueue(0, 0x302) || enqueue(1, 0x202)) return 4;
    if (release_one(0x100, 1) || result[0] != 0x303) return 5;
    if (release_one(0x200, 3) || result[1] != 0x203) return 6;

    policy = fairshare;
    entered = resumed = 0;
    if (enqueue(0, 0x303)) return 7;
    // Ticket 2 has not arrived. Ticket 3 must remain asleep.
    if (drop(0x100) || resumed || wait_for(0x203) != 0x303 || resumed) return 8;
    if (release_one(0x200, 1) || result[0] != 0x303) return 9;
    // Zero is a valid ticket at rollover.
    if (drop(0xffffff00u) || wait_for(3) != 3) return 10;
    return 0;
}
