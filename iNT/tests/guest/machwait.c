#include "calls.h"

typedef unsigned u32;
typedef struct {
    u32 bits, size, remote, local, voucher, id, payload;
    u32 trailer_type, trailer_size;
} Message;
enum {
    send_msg = 1, receive_msg = 2, timeout = 0x100, message_size = 28,
    move_once = 18, make_send = 20, make_once = 21,
    invalid_name = 0x10004002, timed_out = 0x10004003, port_died = 0x10004009
};
static u32 requests, replies;
static _Atomic unsigned phase;
static int exchange;
static long result;
static Message response;

static long poll(u32 port, Message *msg) {
    return call(-31, (word)msg, receive_msg | timeout, 0, sizeof *msg, port, 0);
}

static void worker(void) {
    phase = 1;
    if (exchange) {
        // mach_msg2 sends once, then waits for a reply on another port.
        response.payload = 123;
        word bits = ((word)message_size << 32) | (make_once << 8) | make_send;
        result = call8(-47, (word)&response, send_msg | receive_msg, bits,
                       ((word)replies << 32) | requests, 101ul << 32,
                       (word)replies << 32, sizeof response, 0);
    } else {
        result = call(-31, (word)&response, receive_msg, 0, sizeof response, replies, 0);
    }
    phase = 2;
    call(368, 4, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static int start(int combined) {
    exchange = combined;
    phase = 0;
    return !call(368, 0x20, 0, 1, 0x8ff, 0, 0) && phase == 1;
}

static int finished(long expected) {
    for (unsigned i = 0; i < 100000 && phase == 1; ++i) { }
    return phase == 2 && result == expected;
}

static int check_timeout(int packed) {
    Message msg;
    u32 ratio[2];
    if (call(-89, (word)ratio, 0, 0, 0, 0, 0) || !ratio[0] || !ratio[1]) return 0;
    word before = call(-3, 0, 0, 0, 0, 0, 0);
    long code = packed ?
        call8(-47, (word)&msg, receive_msg | timeout, 0, 0, 0, (word)requests << 32, sizeof msg, 1) :
        call(-31, (word)&msg, receive_msg | timeout, 0, sizeof msg, requests, 1);
    word elapsed = (word)call(-3, 0, 0, 0, 0, 0, 0) - before;
    // A nonzero 1 ms timeout must wait, unlike a zero-timeout poll.
    return code == timed_out && elapsed * ratio[0] >= 1000000ul * ratio[1];
}

int main(void) {
    static word registration[7] = {56, 0, 0, 64, 16};
    static word config[3] = {2, 8, 16};
    if (call(366, (word)worker, (word)worker, 16384, (word)registration, 56, 0) < 0) return 1;
    if (call(368, 0x400, (word)config, sizeof config, 0, 0, 0) ||
        call(367, 0, 0, 0, 0, 0, 0)) return 2;
    u32 task = call(-28, 0, 0, 0, 0, 0, 0);
    if (call(-16, task, 1, (word)&requests, 0, 0, 0) ||
        call(-16, task, 1, (word)&replies, 0, 0, 0)) return 3;

    if (!start(0)) return 4;
    Message msg = {.bits = make_send, .size = message_size, .remote = replies, .id = 100, .payload = 456};
    if (call(-31, (word)&msg, send_msg, message_size, 0, 0, 0)) return 5;
    if (!finished(0) || response.local != replies || response.id != 100 || response.payload != 456) return 6;

    if (!start(1)) return 7;
    if (poll(requests, &msg) || msg.local != requests || msg.id != 101 ||
        msg.payload != 123 || !msg.remote || (msg.bits & 255) != move_once) return 8;
    msg.bits = move_once;
    msg.local = 0;
    msg.id = 102;
    msg.payload = 789;
    if (call(-31, (word)&msg, send_msg, message_size, 0, 0, 0)) return 9;
    if (!finished(0) || response.local != replies || response.id != 102 || response.payload != 789) return 10;
    if (poll(requests, &msg) != timed_out) return 11; // No replay of the send on wake.
    if (!check_timeout(0) || !check_timeout(1)) return 12;

    if (!start(0)) return 13;
    if (call(-19, task, replies, 1, -1, 0, 0)) return 14;
    if (!finished(port_died) || poll(replies, &msg) != invalid_name) return 15;
    return 0;
}
