#include "calls.h"

enum {
    signal_one = -33, signal_all = -34, wait = -36, timedwait = -38,
    terminated = 37, timed_out = 49, create = 3418, destroy = 3419
};
static unsigned sem;
static _Atomic unsigned entered, finished, cancelled;

static int semaphore_rpc(unsigned id) {
    unsigned reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    unsigned m[32];
    m[0] = 19 | (21 << 8);
    m[1] = 40;
    m[2] = task;
    m[3] = reply;
    m[4] = 0;
    m[5] = id;
    if (id == create) {
        m[6] = 0; m[7] = 1; // NDR
        m[8] = 0; m[9] = 0; // FIFO, no permits
    } else {
        m[0] |= 0x80000000u;
        m[6] = 1; m[7] = sem; m[8] = 0; m[9] = 17 << 16; // MOVE_SEND
    }
    if (call(-31, (word)m, 3, 40, sizeof m, reply, 0) || m[5] != id + 100) return 0;
    if (id == destroy) return m[8] == 0;
    if (!(m[0] & 0x80000000u) || m[6] != 1 || !m[7]) return 0;
    sem = m[7];
    return 1;
}

static void worker(void) {
    // Each pair includes one indefinite and one timed waiter.
    unsigned i = entered++;
    long result = i & 1 ? call(timedwait, sem, 5, 0, 0, 0, 0) : call(wait, sem, 0, 0, 0, 0, 0);
    if (result == terminated) ++cancelled;
    else if (result) call(1, 20 + i, 0, 0, 0, 0, 0);
    ++finished;
    call(516, 1, (word)&finished, 0, 0, 0, 0);
    call(368, 4, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static int start_pair(void) {
    unsigned before = finished;
    return !call(368, 0x20, 0, 2, 0x8ff, 0, 0) && entered == before + 2 && finished == before;
}

static int completed(unsigned count) {
    for (;;) {
        unsigned n = finished;
        if (n >= count) return n == count;
        if (call(515, 1, (word)&finished, n, 1000000, 0, 0) < 0) return 0;
    }
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0 ||
        call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 1;
    if (!semaphore_rpc(create)) return 2;

    unsigned ratio[2];
    if (call(-89, (word)ratio, 0, 0, 0, 0, 0) || !ratio[0] || !ratio[1]) return 3;
    word before = call(-3, 0, 0, 0, 0, 0, 0);
    if (call(timedwait, sem, 0, 1000000, 0, 0, 0) != timed_out) return 4;
    word elapsed = (word)call(-3, 0, 0, 0, 0, 0, 0) - before;
    if (elapsed * ratio[0] < 1000000ul * ratio[1]) return 5;

    if (!start_pair() || call(signal_all, sem, 0, 0, 0, 0, 0)) return 6;
    if (!completed(2) || cancelled || call(timedwait, sem, 0, 0, 0, 0, 0) != timed_out) return 7;
    // A broadcast with nobody waiting must not add a permit either.
    if (call(signal_all, sem, 0, 0, 0, 0, 0) ||
        call(timedwait, sem, 0, 0, 0, 0, 0) != timed_out) return 8;

    if (!start_pair() || call(signal_one, sem, 0, 0, 0, 0, 0)) return 9;
    if (!completed(3) || cancelled) return 10;
    // Exactly one waiter must still be blocked when the semaphore dies.
    if (!semaphore_rpc(destroy) || !completed(4) || cancelled != 1) return 11;
    return 0;
}
