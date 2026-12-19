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
    add = 1, remove = 2, enable = 4, disable = 8, oneshot = 16,
    clear = 32, receipt = 64, dispatch = 128, specific = 256,
    trigger = 0x01000000, manager = 0x100000, kevent = 0x80000,
    cooperative = 0x1000000
};
static word main_port, receipt_port;
static volatile unsigned receipts;
static volatile unsigned jobs, events, managers;
static volatile unsigned phase, loops;
static word state;
static long work(word op, word item, word count, word priority) {
    return call(368, op, item, count, priority, 0, 0);
}
static long update(Event *input, Event *result) {
    return call8(374, -1, (word)input, 1, (word)result, result != 0, 0, 0, 0x22);
}
static void fail(word status) {
    call(1, status, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static void worker(word self, word port, word stack, Event *list, word flags, word count) {
    word tls;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(tls));
    if (!self || stack >= self || tls != self + 64 || *(word *)(tls + 16) != port) fail(31);
    if (!port || port == main_port || port != (word)call(-27, 0, 0, 0, 0, 0, 0)) fail(32);
    if (call(372, 0, 0, 0, 0, 0, 0) <= 1) fail(33);
    if (list && count == 1 && (list->flags & 0x4000)) { // EV_ERROR
        if (port != receipt_port || !(flags & 0x20000) || !(flags & kevent)) fail(44);
        if (flags & 0x400000) {
            if (receipts != 1 || *(word *)((word)list - 8) != (word)&state ||
                list->filter != -17 || list->ident != (word)&state || list->data) fail(45);
            ++receipts;
            work(0x100, 0, 0, 0);
        } else {
            if (receipts || !(flags & manager) || list->filter != -8 || list->ident ||
                list->data != 2 || list->udata != 123 || list->ext[0]) fail(46);
            ++receipts;
            work(0x40, 0, 0, 0);
        }
        fail(47);
    }
    if (flags & 0x400000) {
        if (!list || count != 1 || list->filter != -17 || list->ident != (word)&state ||
            *(word *)((word)list - 8) != list->ident) fail(41);
        ++loops;
        receipt_port = port;
        list->flags = remove | receipt;
        work(0x100, (word)list, 1, 0);
    } else if (!(flags & kevent)) {
        if (jobs == 2) {
            phase = 1;
            while (phase == 1) { }
            if (phase != 2 || port != (word)call(-27, 0, 0, 0, 0, 0, 0)) fail(42);
            phase = 3;
            work(4, 0, 0, 0);
            fail(43);
        }
        if (list || count || (flags & 0xfff) != 4 || !!(flags & cooperative) != jobs) fail(34);
        if (work(0x200, 0, 0x8ff, 0)) fail(35);
        ++jobs;
        work(4, 0, 0, 0);
    } else {
        if (!list || count != 1 || list->filter != -10) fail(36);
        if (flags & manager) {
            if (list->ident != 2 || list->data != 17) fail(37);
            ++managers;
            // A bad user pointer is a syscall error. A valid change for a
            // missing port is an EV_ERROR upcall, never a syscall return.
            if (work(0x40, 1, 1, 0) != -14) fail(48);
            receipt_port = port;
            *list = (Event){.filter = -8, .flags = enable, .udata = 123};
            work(0x40, (word)list, 1, 0);
            fail(49);
        } else {
            if (list->ident != 1 || list->udata != 123 || events >= 2 ||
                list->fflags != (events ? 6 : 2) || list->data != 40 + events) fail(38);
            if (++events == 1) {
                // A returned change must re-enable and trigger the same dispatch knote.
                list->flags = enable | specific;
                list->fflags = trigger | 0x80000004u;
                list->data = 41;
                work(0x40, (word)list, 1, 0);
                fail(39);
            }
        }
        work(0x40, 0, 0, 0);
    }
    fail(40);
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    main_port = call(-27, 0, 0, 0, 0, 0, 0);
    long features = call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0);
    if (features < 0 || (features & 0x41) != 0x41) return 1;
    if (work(0x400, 0, sizeof config, 0) != -14 || work(0x20, 0, 1, 0x8ff) != -22) return 2;
    if (work(0x400, (word)config, sizeof config, 0) || call(367, 0, 0, 0, 0, 0, 0)) return 3;
    if (work(4, 0, 0, 0) != -22 || work(0x40, 0, 0, 0) != -22) return 4;
    if (work(0x20, 0, 1, 0) != -22 || work(0x20, 0, 65536, 0x8ff) != -22) return 5;
    if (work(0x30, 0, 2, 0x8ff) != -45 || work(0x30, 0, 1, 0x800008ff) != -22) return 6;
    if (work(0x20, 0, 1, 0x8ff) || jobs != 1) return 7;
    if (work(0x30, 0, 1, 0x8ff) || jobs != 2) return 8;
    if (work(0x80, 0, 0x8ff, 0)) return 9;

    // Explicit workloops exist independently of their first kevent.
    unsigned params[9] = {36, 3, 123, 1, 64, 1};
    word id = ((word)1 << 32) | 123;
    if (call(530, 1, 0, 0, 36, 0, 0) != -14 ||
        call(530, 1, 0, (word)params, 32, 0, 0) != -22 ||
        call(530, 1, 0, (word)params, 36, 0, 0) != -22) return 22;
    params[4] = 31;
    if (call(530, 1, 0, (word)params, 36, 0, 0) ||
        call(530, 1, 0, (word)params, 36, 0, 0) != -17 ||
        call8(375, id, 0, 0, 0, 0, 0, 0, 0x20402) ||
        call8(375, id, 0, 0, 0, 0, 0, 0, 0x40402) != -17) return 23;
    if (call(530, 2, 0, (word)params, 36, 0, 0) ||
        call8(375, id, 0, 0, 0, 0, 0, 0, 0x20402) != -2 ||
        call(530, 2, 0, (word)params, 36, 0, 0) != -2 ||
        call(530, 1, 0, (word)params, 36, 0, 0) ||
        call(530, 2, 0, (word)params, 36, 0, 0)) return 24;

    static Event e = {1, -10, add | disable | clear | dispatch | specific | receipt, 0x8ff, 123, 3};
    Event result;
    if (update(&e, &result) != 1 || !(result.flags & 0x4000) || result.data) return 10;
    e.flags = specific;
    e.fflags = trigger | 0x40000002u;
    if (update(&e, 0) || events) return 11;
    e.flags |= enable;
    e.fflags = 0;
    e.data = 40;
    if (update(&e, 0) || events != 2) return 12;
    e.flags = remove | dispatch | specific;
    if (update(&e, &result) != 1 || !(result.flags & 0x4000) || result.data != 36) return 13;
    e.flags |= enable;
    if (update(&e, 0) || update(&e, 0) != -2) return 14;
    static Event once = {2, -10, add | oneshot, 0, 0, trigger, 0, 17};
    if (update(&once, 0) || managers != 1 || receipts != 1) return 15;
    once.flags = remove;
    if (update(&once, 0) != -2 || update(0, 0) != -14) return 16;
    if ((word)call(-27, 0, 0, 0, 0, 0, 0) != main_port) return 17;
    static Event loop = {.filter = -17, .flags = add | enable,
                         .qos = 0x8ff, .fflags = 0x111, .ext = {0, 0, 1, 1}};
    loop.ident = loop.ext[1] = (word)&state;
    if (call8(375, loop.ident, (word)&loop, 1, (word)&result, 1, 0, 0, 0x403) || loops) return 18;
    state = 1;
    if (call8(375, loop.ident, (word)&loop, 1, (word)&result, 1, 0, 0, 0x403) || loops != 1 || receipts != 2) return 19;
    // Neither spin loop issues a syscall. Both contexts must get a time slice.
    if (work(0x20, 0, 1, 0x8ff) || phase != 1) return 20;
    phase = 2;
    while (phase == 2) { }
    if (phase != 3 || (word)call(-27, 0, 0, 0, 0, 0, 0) != main_port) return 21;
    return 0;
}
