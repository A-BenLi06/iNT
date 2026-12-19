// Mixed Mach descriptors, following iDroid kernel/ipc.cpp and XNU message.h.
#include "calls.h"

#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)
typedef unsigned u32;
typedef unsigned char byte;
enum {
    page = 16384, move_receive = 16, move_send = 17, copy_send = 19, make_send = 20,
    complex = 0x80000000u, both = 0x30000, receive_right = 0x20000, send_right = 0x10000,
    bad_data = 0x10000002, full = 0x10000004, truncated = 0x10000008, bad_right = 0x1000000a,
    bad_memory = 0x1000000c, oversized = 0x1000000e, bad_type = 0x1000000f,
    timed_out = 0x10004003, too_large = 0x10004004, bad_buffer = 0x10004008
};
#pragma pack(push, 4)
typedef struct {
    word address;
    byte deallocate, copy, pad, type;
    u32 size;
} Memory;
typedef struct { u32 name, pad; unsigned short reserved; byte disposition, type; } Port;
typedef struct {
    u32 bits, size, remote, local, voucher, id, count;
    Memory first;
    Port right;
    Memory second, empty;
    u32 marker;
} Message;
typedef struct { Message msg; u32 type, size; } Buffer;
#pragma pack(pop)
_Static_assert(sizeof(Message) == 92 && sizeof(Memory) == 16 && sizeof(Port) == 12, "Mach LP64");
static u32 task;

static u32 port(void) {
    u32 name = 0;
    if (call(-16, task, 1, (word)&name, 0, 0, 0) || call(-21, task, name, name, make_send, 0, 0)) return 0;
    return name;
}
static u32 rights(u32 name) {
    u32 bits = 0;
    return call(-76, task, name, (word)&bits, 0, 0, 0) ? 0 : bits;
}
static long send(Message *m) { return call(-31, (word)m, 1, m->size, 0, 0, 0); }
static long receive(u32 name, Buffer *buf, u32 options, u32 size) {
    return call(-31, (word)buf, 0x102 | options, 0, size, name, 0);
}
static long release(word address, word length) { return call(-12, task, address, length, 0, 0, 0); }
static long destroy(u32 name) { return call(-19, task, name, 1, -1, 0, 0); }
static long protect(word address, word length, unsigned prot) {
    return call(-14, task, address, length, 0, prot, 0);
}

static int mixed(u32 inbox) {
    const u32 length = 2 * page + 27;
    word base = 0;
    u32 moved = port();
    CHECK(moved && !call(-10, task, (word)&base, 4 * page, 1, 0, 0));
    byte *source = (byte *)(base + page - 7);
    for (u32 i = 0; i < length; ++i) source[i] = (byte)(i ^ 0x5a);
    source[-1] = source[length] = 0xcc;
    Message m = {
        .bits = complex | copy_send, .size = sizeof m, .remote = inbox, .id = 600, .count = 4,
        .first = {(word)source, 1, 1, 0xab, 1, length},
        .right = {.name = moved, .disposition = move_receive},
        .second = {(word)source + 2, 0, 0, 0xcd, 3, 9},
        .empty = {~0ul, 1, 1, 0xef, 1, 0}, .marker = 0xa1b2c3d4
    };
    Buffer out;
    // A failure in a later descriptor must leave the original pages and
    // the receive right available, even with an unaligned first address.
    m.empty.size = 2;
    CHECK(send(&m) == bad_memory);
    m.empty.size = 0;
    m.empty.copy = 2;
    CHECK(send(&m) == bad_type);
    m.empty.copy = 1;
    m.size -= 8;
    CHECK(send(&m) == truncated);
    m.size += 8;
    m.right.name = 123;
    CHECK(send(&m) == bad_right);
    m.right.name = moved;
    CHECK(!protect(base + page, page, 0) && send(&m) == bad_memory);
    CHECK(!protect(base + page, page, 3) && rights(moved) == both && source[0] == 0x5a);
    CHECK(receive(inbox, &out, 0, sizeof out) == timed_out);
    CHECK(!send(&m) && rights(moved) == send_right);
    // All four pages of the source were released, including both edges.
    CHECK(call(-10, task, (word)&base, 4 * page, 0, 0, 0) == 0);
    CHECK(source[0] == 0 && source[length - 1] == 0);
    source[2] = 99;
    CHECK(receive(inbox, &out, 4, 24) == too_large && out.msg.size == sizeof m);
    CHECK(receive(inbox, (Buffer *)1, 0, sizeof out) == bad_buffer && rights(moved) == send_right);
    CHECK(!receive(inbox, &out, 0, sizeof out));
    CHECK(rights(moved) == both && out.msg.right.name == moved && out.msg.right.disposition == move_receive);
    CHECK(out.msg.marker == m.marker && out.msg.count == 4 && out.size == 8 && !out.type);
    Memory a = out.msg.first, b = out.msg.second, c = out.msg.empty;
    CHECK(a.size == length && a.address % page == page - 7 && a.deallocate && a.copy && !a.pad && a.type == 1);
    CHECK(b.size == 9 && b.address && !(b.address % page) && !b.copy && !b.deallocate && !b.pad && b.type == 3);
    CHECK(!c.address && !c.size && c.deallocate && c.copy && !c.pad && c.type == 1);
    byte *first = (byte *)a.address, *second = (byte *)b.address;
    CHECK(!first[-1] && !first[length] && !second[9]);
    for (u32 i = 0; i < length; ++i) CHECK(first[i] == (byte)(i ^ 0x5a));
    for (u32 i = 0; i < 9; ++i) CHECK(second[i] == first[i + 2]);
    first[2] = 42;
    CHECK(second[0] == (2 ^ 0x5a) && source[2] == 99);
    CHECK(!release(a.address, length) && !release(b.address, b.size));
    CHECK(!release(base, 4 * page) && !destroy(moved));
    return 0;
}

int main(void) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    u32 inbox = port();
    CHECK(task && inbox);
    int status = mixed(inbox);
    if (status) return status;

    word src = 0;
    CHECK(!call(-10, task, (word)&src, 2u << 20, 1, 0, 0));
    for (int i = 0; i < 2; ++i) {
        u32 carried = port();
        Message m = {
            .bits = complex | copy_send, .size = sizeof m, .remote = inbox, .count = 4,
            .first = {src, 0, 1, 0, 1, 2u << 20},
            .right = {.name = carried, .disposition = move_receive},
            .second = {.type = 1}, .empty = {.type = 1}
        };
        CHECK(carried && !send(&m));
        m.right.name = 0;
        CHECK(send(&m) == full);
        Buffer out;
        CHECK(receive(inbox, &out, 0, 24) == too_large);
        CHECK(!(rights(carried) & receive_right));
        CHECK(!send(&m) && !destroy(inbox));
        inbox = port();
        CHECK(inbox);
    }
    return 0;
}
