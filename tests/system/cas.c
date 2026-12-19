// Probe the embedded CAS MIG interface through the original libSystem.
typedef unsigned u32;
typedef unsigned long word;
extern u32 bootstrap_port, mach_task_self_;
extern int bootstrap_look_up(u32, const char *, u32 *);
extern u32 mach_reply_port(void);
extern int mach_msg(void *, u32, u32, u32, u32, u32, u32);
extern int vm_deallocate(u32, word, word);
extern int mach_port_mod_refs(u32, u32, int, int);
extern int mach_port_deallocate(u32, u32);
extern long write(int, const void *, word);

#pragma pack(push, 4)
typedef struct { u32 bits, size, remote, local, voucher, id; } Header;
typedef struct { Header h; u32 ndr[2], selector; } Request;
typedef struct {
    Header h;
    u32 descriptors;
    word address;
    unsigned char deallocate, copy, pad, type;
    u32 size, ndr[2], count;
} Reply;
#pragma pack(pop)
_Static_assert(sizeof(Request) == 36 && sizeof(Reply) == 56, "unexpected CAS MIG ABI");

typedef struct { volatile unsigned char *bytes; u32 size; } Mapping;
enum {
    send_msg = 1, receive_msg = 2, receive_large = 4, receive_timeout = 0x100,
    too_large = 0x10004004, get_displays = 40232
};

static int query(u32 server, u32 reply, int short_buffer, Mapping *result) {
    union { Request req; Reply rep; unsigned char space[160]; } m;
    m.req = (Request){{19 | (21 << 8), sizeof(Request), server, reply, 0, get_displays}, {0, 1}, 0};
    u32 receive = receive_msg | receive_timeout;
    if (short_buffer) {
        // MACH_RCV_LARGE reports the required size and preserves the same reply.
        if (mach_msg(&m, send_msg | receive | receive_large, sizeof(Request), sizeof(Request),
                     reply, 1000, 0) != too_large || m.rep.h.size != sizeof(Reply)) return 12;
        if (mach_msg(&m, receive, 0, sizeof(m), reply, 1000, 0)) return 13;
    } else if (mach_msg(&m, send_msg | receive, sizeof(Request), sizeof(m), reply, 1000, 0)) return 4;
    const Reply *r = &m.rep;
    if (r->h.id != get_displays + 100 || r->h.remote || r->h.local != reply) return 5;
    if (!(r->h.bits & 0x80000000u) || r->h.size != sizeof *r || r->descriptors != 1) return 6;
    if (r->type != 1 || !r->address || r->size != r->count || r->size < 8 || r->ndr[1] != 1) return 7;
    result->bytes = (volatile unsigned char *)r->address;
    result->size = r->size;
    return 0;
}

int main(int argc, char **argv) {
    u32 server = 0;
    if (!mach_task_self_ || !bootstrap_port) return 1;
    if (bootstrap_look_up(bootstrap_port, "com.apple.CARenderServer", &server) || !server) return 2;
    u32 reply = mach_reply_port();
    if (!reply) return 3;
    if (argc == 4) {
        union { Request req; u32 words[320]; } info;
        info.req = (Request){{19 | (21 << 8), sizeof(Request), server, reply, 0, 40233}, {0, 1}, 1};
        if (mach_msg(&info, send_msg | receive_msg | receive_timeout, sizeof(Request),
                     sizeof(info), reply, 1000, 0) || info.words[5] != 40333 ||
            info.words[6] != 6 || info.words[1] < 0x208) return 18;
        for (unsigned i = 0; i < 2; ++i) {
            unsigned expected = 0;
            for (char *p = argv[i + 2]; *p; ++p) expected = expected * 10 + (*p - '0');
            if (info.words[32 + i] != expected) return 19;
        }
    }
    Mapping first, second;
    int error = query(server, reply, 1, &first);
    if (error) return error;
    error = query(server, reply, 0, &second);
    if (error) return error;
    if (first.bytes == second.bytes || first.size != second.size) return 14;
    for (u32 i = 0; i < first.size; ++i)
        if (first.bytes[i] != second.bytes[i]) return 15;
    // A writable OOL reply belongs to this receiver. Changes and page
    // deallocation must leave other, concurrently held replies intact.
    unsigned char original = second.bytes[0];
    first.bytes[0] ^= 0xff;
    if (second.bytes[0] != original) return 16;
    if (vm_deallocate(mach_task_self_, (word)first.bytes, first.size)) return 9;
    if (second.bytes[0] != original || write(1, (const void *)second.bytes, second.size) != second.size) return 8;
    if (vm_deallocate(mach_task_self_, (word)second.bytes, second.size)) return 17;
    if (mach_port_mod_refs(mach_task_self_, reply, 1, -1)) return 10;
    if (mach_port_deallocate(mach_task_self_, server)) return 11;
    if (argc > 1 && argv[1][0] == 'u') return second.bytes[0];
    return 0;
}
