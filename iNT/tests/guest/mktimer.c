#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 bits, size, remote, local, voucher, id;
    word unused[3];
    u32 trailer_type, trailer_size;
} Expiration;
_Static_assert(sizeof(Expiration) == 56, "mk_timer_expire_msg_t and minimal trailer");

enum {
    create = -91, destroy = -92, arm = -93, cancel = -94, arm_leeway = -95,
    critical = 1, receive_type = 1 << 17, set_right = 3,
    invalid_receiver = 0x10004002, timed_out = 0x10004003
};
static u32 ratio[2];
static word now(void) {
    return call(-3, 0, 0, 0, 0, 0, 0);
}

static word ticks(word ms) {
    return (ms * 1000000 * ratio[1] + ratio[0] - 1) / ratio[0];
}

static long receive(u32 name, Expiration *msg, u32 timeout_ms) {
    return call(-31, (word)msg, 2 | 0x100, 0, sizeof *msg, name, timeout_ms);
}

static int expires(u32 set, u32 timer, word deadline) {
    Expiration msg;
    return !receive(set, &msg, 1000) && now() >= deadline &&
           msg.local == timer && !msg.remote && !msg.voucher && !msg.id && msg.size == 48 &&
           !msg.unused[0] && !msg.unused[1] && !msg.unused[2] &&
           !msg.trailer_type && msg.trailer_size == 8;
}

int main(void) {
    u32 task = call(-28, 0, 0, 0, 0, 0, 0), set = 0, type;
    if (!task || call(-89, (word)ratio, 0, 0, 0, 0, 0) || !ratio[0] || !ratio[1]) return 1;
    if (call(-16, task, set_right, (word)&set, 0, 0, 0) || !set) return 2;
    u32 a = call(create, 0, 0, 0, 0, 0, 0), b = call(create, 0, 0, 0, 0, 0, 0);
    if (!a || !b || a == b || call(-76, task, a, (word)&type, 0, 0, 0) || type != receive_type)
        return 3;
    if (call(-22, task, a, set, 0, 0, 0) || call(-22, task, b, set, 0, 0, 0)) return 4;

    // The receive timeout is in milliseconds. Timer deadlines use absolute Mach ticks.
    word deadline = now() + ticks(100), previous = 0;
    if (call(arm, a, deadline, 0, 0, 0, 0)) return 5;
    Expiration msg;
    word start = now();
    if (receive(set, &msg, 1) != timed_out || now() - start < ticks(1)) return 6;
    if (call(cancel, a, (word)&previous, 0, 0, 0, 0) || previous != deadline) return 7;
    if (call(cancel, a, (word)&previous, 0, 0, 0, 0) || previous) return 8;

    // Wait beyond the cancelled deadline. Only b can post an expiration.
    deadline += ticks(10);
    if (call(arm_leeway, b, critical, deadline, ticks(1), 0, 0) || !expires(set, b, deadline))
        return 9;
    previous = ~0ul;
    if (call(cancel, b, (word)&previous, 0, 0, 0, 0) || previous) return 10;
    if (receive(set, &msg, 0) != timed_out) return 11;

    // Destroy b while armed. Its queued deadline must not affect a or the set.
    deadline = now() + ticks(10);
    if (call(arm, b, deadline, 0, 0, 0, 0) || call(destroy, b, 0, 0, 0, 0, 0) ||
        receive(b, &msg, 0) != invalid_receiver) return 12;
    deadline += ticks(10);
    if (call(arm, a, deadline, 0, 0, 0, 0) || !expires(set, a, deadline)) return 13;
    if (call(destroy, a, 0, 0, 0, 0, 0) || receive(set, &msg, 0) != timed_out) return 14;
    return call(-19, task, set, set_right, -1, 0, 0) ? 15 : 0;
}
