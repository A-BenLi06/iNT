#include "calls.h"

typedef struct {
    word ident;
    short filter;
    unsigned short flags;
    unsigned qos;
    word udata;
    unsigned fflags, xflags;
    long data;
    word ext[4];
} Event;
_Static_assert(sizeof(Event) == 72, "kevent_qos_s");
enum {
    add = 1, remove = 2, enable = 4, disable = 8, receipt = 64, error = 0x4000,
    wait = 4, wake = 8, end_owner = 0x20, discover = 0x80, ignore_stale = 0x100,
    intermediate = 0x200, immediate = 1, errors = 2, workloop = 0x400
};
static word state, ports[2];
static volatile unsigned entered, finished[2];

static Event note(word ident, unsigned flags, unsigned command) {
    return (Event){ident, -17, flags, 0x8ff, (word)&state, command};
}

static long submit(Event *list, unsigned count, Event *out, unsigned capacity) {
    return call8(375, (word)&state, (word)list, count, (word)out, capacity,
                 0, 0, workloop | immediate | errors);
}

static long update(Event e) {
    Event result;
    long n = submit(&e, 1, &result, 1);
    if (n == 1 && (result.flags & error)) return -result.data;
    return n;
}

static void worker(word self, word port) {
    unsigned index = entered++;
    if (index >= 2 || !self || !port) call(1, 31, 0, 0, 0, 0, 0);
    ports[index] = port;
    Event list[2];
    if (index) {
        // As in libdispatch, an intermediate owner hint precedes SYNC_WAIT.
        // It must not prematurely wake the first waiter.
        list[0] = note(ports[0], add | disable, wake | discover | intermediate | ignore_stale);
        list[0].ext[1] = (word)&state;
    }
    list[index] = note(port, add | disable | (index ? 0 : receipt), wait);
    long n = submit(list, index + 1, list, index + 1);
    if (index ? n != 0 : (n != 1 || list[0].ident != port || !(list[0].flags & error) || list[0].data))
        call(1, 32, 0, 0, 0, 0, 0);
    finished[index] = 1;
    call(368, 4, 0, 0, 0, 0, 0);
    __builtin_trap();
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    word self = call(-27, 0, 0, 0, 0, 0, 0);
    if (!self || call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    if (update(note((word)&state, add | disable, wait)) != -22 ||
        update(note(self, add, wait)) != -22) return 3;
    Event pending = note(self, add | disable, wait);
    if (submit(&pending, 1, 0, 0) != -45) return 4;
    // A preposted wake makes a subsequent wait complete without a context switch.
    if (update(note(self, add | disable, wake)) || update(pending) ||
        update(note(self, remove | enable, wake | end_owner))) return 5;
    if (update(note(self, remove, wake)) != -2) return 6;

    if (call(368, 0x20, 0, 2, 0x8ff, 0, 0) || entered != 2 ||
        !ports[0] || ports[0] == ports[1] || finished[0] || finished[1]) return 7;
    if (update(note(ports[0], add | disable, wait)) != -18) return 8;
    Event stale = note(ports[0], add | disable, wake | discover);
    stale.ext[1] = (word)&state;
    stale.ext[2] = stale.ext[3] = 1;
    if (update(stale) != -70) return 9;
    stale.fflags |= ignore_stale;
    if (update(stale) || finished[0]) return 10;
    if (update(note(ports[1], add | disable, wake | discover))) return 11;
    for (unsigned i = 0; i < 100000 && !finished[1]; ++i) { }
    if (finished[0] || !finished[1]) return 12;
    if (update(note(ports[1], remove | enable, wake | end_owner))) return 13;
    // EV_DELETE must also release an outstanding wait with its own receipt.
    if (update(note(ports[0], remove | enable, wake | end_owner))) return 14;
    for (unsigned i = 0; i < 100000 && !finished[0]; ++i) { }
    if (!finished[0]) return 15;
    return 0;
}
