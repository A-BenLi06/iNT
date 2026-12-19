#include "calls.h"

typedef unsigned u32;
enum {
    page = 16384, make_entry = 4817, vm_map = 4811, move_send = 17, copy_send = 19,
    make_send = 20, make_once = 21, send_right = 1 << 16, invalid_argument = 4,
    shortage = 6, invalid_right = 0x1000000a, too_large = 0x10004004,
    masked_rw = 0x43, vm_copy = 0x200000, vm_share = 0x400000
};
static const u32 complex_bit = 0x80000000u;

// The two MIG calls made for a large dispatch payload use four-byte packing.
#pragma pack(push, 4)
typedef struct { u32 bits, size, remote, local, voucher, id; } Header;
typedef struct { Header h; u32 descriptors, name, pad, disposition; } PortMessage;
typedef struct { PortMessage port; u32 ndr[2]; word length, source; u32 permission; } Make;
typedef struct { PortMessage port; u32 ndr[2]; word length; } Entry;
typedef struct {
    PortMessage port;
    u32 ndr[2];
    word address, length, mask;
    u32 flags;
    word offset;
    u32 copy, current, maximum, inherit;
} Map;
typedef struct { Header h; u32 ndr[2], code; word address; } Reply;
#pragma pack(pop)
_Static_assert(sizeof(Make) == 68 && sizeof(Entry) == 56, "mach_make_memory_entry layout");
_Static_assert(sizeof(Map) == 100 && sizeof(Reply) == 44, "mach_vm_map layout");

static u32 task, port, inbox;
static union { Make make; Entry entry; Map map; Reply reply; } message;

static int rpc(u32 id, u32 size, u32 discard_port) {
    Header *h = &message.reply.h;
    *h = (Header){complex_bit | copy_send | (make_once << 8), size, task, discard_port ? discard_port : port, 0, id};
    if (discard_port) return call(-31, (word)&message, 1, size, 0, 0, 0);
    return call(-31, (word)&message, 3, size, sizeof message, port, 0);
}

static u32 rights(u32 name) {
    u32 type = 0;
    return call(-76, task, name, (word)&type, 0, 0, 0) ? 0 : type;
}

static u32 map_entry_mode(u32 name, word length, word offset, u32 prot, u32 copy, word *address) {
    message.map = (Map){
        .port = {.descriptors = 1, .name = name, .disposition = copy_send << 16},
        .ndr = {0, 1}, .length = length, .flags = 1, .copy = copy,
        .offset = offset, .current = prot, .maximum = prot, .inherit = 2
    };
    u32 error = rpc(vm_map, sizeof(Map), 0);
    if (error) return error;
    Reply *r = &message.reply;
    if (r->h.id != vm_map + 100 || r->h.local != port || (r->h.bits & complex_bit) ||
        r->h.size != (r->code ? 36 : sizeof *r) || r->ndr[0] || r->ndr[1] != 1) return ~0u;
    if (r->code) return r->code;
    if (!r->address || r->address % page) return ~0u;
    *address = r->address;
    return 0;
}

static u32 map_entry(u32 name, word length, word offset, u32 prot, word *address) {
    return map_entry_mode(name, length, offset, prot, 1, address);
}

static int rejected(u32 name, word length) {
    word address;
    u32 error = map_entry(name, length, 0, masked_rw, &address);
    return error == invalid_argument || error == invalid_right;
}

static int transfer(u32 *name, u32 disposition, word length) {
    PortMessage packet = {
        .h = {complex_bit | copy_send, sizeof packet, inbox, 0, 0, 101},
        .descriptors = 1, .name = *name, .disposition = disposition << 16
    };
    if (call(-31, (word)&packet, 1, sizeof packet, 0, 0, 0)) return 11;
    if (disposition == copy_send) {
        if (rights(*name) != send_right || call(-18, task, *name, 0, 0, 0, 0)) return 12;
    }
    // The queue now owns the sole reference. A stale name cannot map the entry.
    if (rights(*name) || !rejected(*name, length)) return 13;
    struct { PortMessage packet; u32 trailer[2]; } out;
    if (call(-31, (word)&out, 2 | 4 | 0x100, 0, sizeof(Header), inbox, 0) != too_large ||
        out.packet.h.size != sizeof packet || rights(*name)) return 14;
    if (call(-31, (word)&out, 2 | 0x100, 0, sizeof out, inbox, 0)) return 14;
    PortMessage *p = &out.packet;
    if (p->h.id != 101 || p->h.local != inbox || !(p->h.bits & complex_bit) || p->h.size != sizeof *p ||
        p->descriptors != 1 || p->disposition != move_send << 16 || rights(p->name) != send_right) return 15;
    *name = p->name;
    return 0;
}

static unsigned char pattern(word offset) {
    return 1 + (offset % 251);
}

static int make_entry_mode(word source, word length, u32 permission, u32 discard_port) {
    message.make = (Make){
        .port = {.descriptors = 1, .disposition = copy_send << 16}, .ndr = {0, 1},
        .length = length, .source = source, .permission = permission
    };
    return rpc(make_entry, sizeof(Make), discard_port);
}

static int make(word source, word length, u32 prot, u32 discard_port) {
    return make_entry_mode(source, length, vm_copy | prot, discard_port);
}

static int purgeable_reader(void) {
    word source = 0, alias;
    if (call(-10, task, (word)&source, page, 3, 0, 0)) return 130;
    if (make_entry_mode(source, page, vm_share | 1, 0) ||
        message.entry.port.h.size != sizeof(Entry)) return 131;
    u32 name = message.entry.port.name;
    const u32 kern_invalid_right = 17;
    if (map_entry_mode(name, page, 0, 3, 0, &alias) != kern_invalid_right ||
        map_entry_mode(name, page, 0, 1, 0, &alias)) return 132;
    *(volatile u32*)source = 42;
    if (*(volatile u32*)alias != 42) return 133;
    u32 state = 2;
    if (call(-11, task, source, 0, (word)&state, 0, 0) || *(volatile u32*)alias) return 134;
    if (call(-12, task, source, page, 0, 0, 0) || call(-12, task, alias, page, 0, 0, 0) ||
        call(-18, task, name, 0, 0, 0, 0)) return 135;
    return 0;
}

static int shared_entry(void) {
    word source = 0, shared, copied, tail;
    const word length = 2 * page;
    if (call(-10, task, (word)&source, length, 1, 0, 0) || source % page) return 111;
    volatile unsigned char *original = (volatile unsigned char *)source;
    original[0] = 1;
    original[length - 1] = 2;
    if (make_entry_mode(source, length, vm_share | masked_rw, 0) ||
        message.entry.port.h.size != sizeof(Entry) || message.entry.length != length) return 112;
    u32 name = message.entry.port.name;
    if (rights(name) != send_right || map_entry_mode(name, length, 0, masked_rw, 0, &shared) ||
        shared == source) return 113;
    volatile unsigned char *alias = (volatile unsigned char *)shared;
    if (alias[0] != 1 || alias[length - 1] != 2) return 114;
    original[0] = 3;
    alias[length - 1] = 4;
    if (alias[0] != 3 || original[length - 1] != 4) return 115;

    // A private mapping snapshots the current contents even for a shared entry.
    if (map_entry(name, length, 0, masked_rw, &copied)) return 116;
    volatile unsigned char *snapshot = (volatile unsigned char *)copied;
    original[0] = 5;
    alias[length - 1] = 6;
    if (snapshot[0] != 3 || snapshot[length - 1] != 4) return 117;
    snapshot[0] = 7;
    if (alias[0] != 5 || original[0] != 5) return 118;

    // The entry can still create aliases after the original mapping is gone.
    if (call(-12, task, source, length, 0, 0, 0) ||
        map_entry_mode(name, page, page, masked_rw, 0, &tail)) return 119;
    volatile unsigned char *last = (volatile unsigned char *)tail;
    if (last[page - 1] != 6 || call(-18, task, name, 0, 0, 0, 0) || rights(name)) return 120;
    last[page - 1] = 8;
    if (alias[length - 1] != 8 || snapshot[length - 1] != 4) return 121;
    if (call(-12, task, shared, length, 0, 0, 0) || last[page - 1] != 8 ||
        call(-12, task, tail, page, 0, 0, 0) || call(-12, task, copied, length, 0, 0, 0)) return 122;
    return 0;
}

static int snapshot(word length, u32 disposition) {
    word source = 0, rounded = (length + page - 1) & ~(word)(page - 1);
    if (call(-10, task, (word)&source, rounded, 1, 0, 0)) return 4;
    volatile unsigned char *bytes = (volatile unsigned char *)source;
    // Poison even the bytes beyond the request to catch copying a full last page.
    for (word i = 0; i < rounded; ++i) bytes[i] = pattern(i);
    if (make(source, length, masked_rw, 0)) return 5;
    Entry *e = &message.entry;
    if (e->port.h.id != make_entry + 100 || e->port.h.local != port ||
        !(e->port.h.bits & complex_bit) || e->port.h.size != sizeof *e) return 6;
    if (e->port.descriptors != 1 || e->port.disposition != move_send << 16 ||
        e->ndr[0] || e->ndr[1] != 1 || e->length != rounded) return 7;
    u32 name = e->port.name;
    if (!name || name == ~0u || rights(name) != send_right) return 8;
    if (bytes[0] != pattern(0) || bytes[length - 1] != pattern(length - 1)) return 9;
    bytes[0] = bytes[length - 1] = 0;
    if (call(-12, task, source, rounded, 0, 0, 0)) return 10;
    int error = transfer(&name, disposition, length);
    if (error) return error;

    word a, b;
    if (map_entry(name, length, 0, masked_rw, &a)) return 16;
    volatile unsigned char *first = (volatile unsigned char *)a;
    for (word i = 0; i < length; ++i) if (first[i] != pattern(i)) return 17;
    for (word i = length; i < rounded; ++i) if (first[i]) return 18;
    first[0] = 0;
    if (map_entry(name, length, 0, masked_rw, &b) || a == b) return 19;
    volatile unsigned char *second = (volatile unsigned char *)b;
    if (second[0] != pattern(0) || first[0]) return 20;
    second[length - 1] = 0;
    if (first[length - 1] != pattern(length - 1)) return 21;
    if (call(-18, task, name, 0, 0, 0, 0) || rights(name)) return 22;
    if (!rejected(name, length)) return 23;
    if (first[0] || second[0] != pattern(0) || first[length - 1] != pattern(length - 1) ||
        second[length - 1]) return 24;
    if (call(-12, task, a, rounded, 0, 0, 0)) return 25;
    second[0] = 42;
    if (second[0] != 42 || call(-12, task, b, rounded, 0, 0, 0)) return 26;
    return 0;
}

static int queued_entries(word source) {
    // One send right per entry, all moved to a queue. Failed transfers must
    // leave the right intact. Queued entries still count towards the limit.
    u32 target = 0;
    word options[] = {(256ul << 32) | 2, 0}; // MPO_QLIMIT
    if (call(-24, task, (word)options, 0, (word)&target, 0, 0) || !target) return 101;
    PortMessage packet = {
        .h = {complex_bit | make_send, sizeof packet, target, 0, 0, 102},
        .descriptors = 1, .disposition = move_send << 16
    };
    for (int i = 0; i < 256; ++i) {
        if (make(source, page, 1, 0) || message.entry.port.h.size != sizeof(Entry)) return 102;
        packet.name = message.entry.port.name;
        if (!i) {
            struct { PortMessage packet; u32 name, pad, disposition; } twice = {packet, packet.name, 0, move_send << 16};
            twice.packet.h.size = sizeof twice;
            twice.packet.descriptors = 2;
            if (call(-31, (word)&twice, 1, sizeof twice, 0, 0, 0) != invalid_right ||
                rights(packet.name) != send_right) return 103;
        }
        if (call(-31, (word)&packet, 1, sizeof packet, 0, 0, 0) || rights(packet.name)) return 104;
    }
    if (make(source, page, 1, 0) || message.reply.h.size != 36 || message.reply.code != shortage) return 105;
    // A short receive without MACH_RCV_LARGE drops one entry. Destroying
    // the destination must then free the other 255 slots.
    if (call(-31, (word)&message, 2 | 0x100, 0, sizeof(Header), target, 0) != too_large) return 106;
    if (make(source, page, 1, 0) || message.entry.port.h.size != sizeof(Entry) ||
        call(-18, task, message.entry.port.name, 0, 0, 0, 0)) return 107;
    if (call(-19, task, target, 1, -1, 0, 0)) return 108;
    return 0;
}

static int boundaries(void) {
    word source = 0, address;
    if (call(-10, task, (word)&source, 2 * page, 1, 0, 0)) return 91;
    *(volatile unsigned char *)(source + page) = 42;
    for (int pass = 0; pass < 2; ++pass) {
        int result = queued_entries(source);
        if (result) return result;
    }
    // Exceed the entry limit without ever receiving a send right. Destroying
    // each reply port must also release the snapshot held in its queue.
    for (int i = 0; i < 260; ++i) {
        u32 discard = call(-26, 0, 0, 0, 0, 0, 0);
        if (!discard || make(source, page, masked_rw, discard)) return 92;
        if (call(-19, task, discard, 1, -1, 0, 0)) return 93;
    }
    if (make(source, 2 * page, 1, 0) || message.entry.port.h.size != sizeof(Entry)) return 94;
    u32 name = message.entry.port.name;
    if (map_entry(name, page, 0, 3, &address) != 17) return 95;
    if (map_entry(name, page, 1, masked_rw, &address) != invalid_argument) return 96;
    if (map_entry(name, page + 1, page, masked_rw, &address) != invalid_argument) return 97;
    if (map_entry(name, page, page, masked_rw, &address) || *(volatile unsigned char *)address != 42) return 98;
    if (call(74, address, page, 3, 0, 0, 0) != -13) return 99;
    if (call(-18, task, name, 0, 0, 0, 0) || call(-12, task, address, page, 0, 0, 0) ||
        call(-12, task, source, 2 * page, 0, 0, 0)) return 100;
    return 0;
}

int main(void) {
    task = call(-28, 0, 0, 0, 0, 0, 0);
    port = call(-26, 0, 0, 0, 0, 0, 0);
    if (!task || !port || call(-16, task, 1, (word)&inbox, 0, 0, 0)) return 1;
    if (call(-21, task, inbox, inbox, make_send, 0, 0)) return 2;
    if (!rejected(inbox, page) || !rejected(~0u, page)) return 3;
    // Use separate exit-code ranges for the dispatch payload, a full 64 KiB,
    // and a single byte above a page boundary.
    int result = snapshot(0x609b, copy_send);
    if (result) return result;
    result = snapshot(4 * page, move_send);
    if (result) return 32 + result;
    result = snapshot(page + 1, move_send);
    if (result) return 64 + result;
    result = boundaries();
    if (!result) result = purgeable_reader();
    return result ? result : shared_entry();
}
