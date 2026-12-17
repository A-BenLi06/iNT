// Drive the two BoardServices channels used by UIKit through Apple's libSystem.
typedef unsigned u32;
typedef unsigned long u64;
extern u32 bootstrap_port, mach_task_self_;
extern int bootstrap_look_up(u32, const char *, u32 *);
extern int mach_port_allocate(u32, int, u32 *);
extern int mach_port_insert_right(u32, u32, u32, u32);
extern int mach_port_mod_refs(u32, u32, int, int);
extern int mach_port_deallocate(u32, u32);
extern u32 mach_reply_port(void);
extern int mach_msg(void *, u32, u32, u32, u32, u32, u32);
extern u64 strlen(const char *);
extern long write(int, const void *, u64);

typedef struct { u32 bits, size, remote, local, voucher, id; } Header;
typedef struct { Header h; u32 words[16384]; } Packet;
_Static_assert(sizeof(Header) == 24 && sizeof(u64) == 8, "unexpected Mach ABI");

enum {
    receive_right = 1, move_receive = 16, copy_send = 19, make_send = 20, make_send_once = 21,
    send_msg = 1, receive_msg = 2, receive_timeout = 0x100, complex = 0x80000000u,
    wint = 0x77494e74, oneway = 0x10000000, reply = 0x20000000, request = 0x40000000,
    wint_magic = 0x42133742, xpc_magic = 0x40585043, version = 5,
    boolean = 0x2000, signed_int = 0x3000, unsigned_int = 0x4000, string = 0x9000, dictionary = 0xf000
};

// All outbound values are test literals. XPC sizes count bytes, excluding type and size.
static Packet outgoing, incoming;
static u32 *next;

static void begin(u32 destination, u32 id, u32 reply_port) {
    u32 bits = copy_send | (reply_port ? make_send_once << 8 : 0);
    outgoing.h = (Header){bits, 0, destination, reply_port, 0, id};
    next = outgoing.words;
}

static void descriptor(u32 port, u32 disposition) {
    *next++ = port;
    *next++ = 0;
    *next++ = disposition << 16;
}

static u32 *dict(u32 count) {
    *next++ = dictionary;
    u32 *size = next++;
    *next++ = count;
    return size;
}

static void end(u32 *size) { *size = (u32)(next - size - 1) * 4; }

static u32 *body(u32 count) {
    *next++ = outgoing.h.id == wint ? wint_magic : xpc_magic;
    *next++ = version;
    return dict(count);
}

static void text(const char *s) {
    u32 n = (u32)strlen(s) + 1;
    unsigned char *p = (unsigned char *)next;
    for (u32 i = 0; i < n; ++i) p[i] = s[i];
    while (n % 4) p[n++] = 0;
    next += n / 4;
}

static void field(const char *key, const char *value) {
    text(key);
    *next++ = string;
    *next++ = (u32)strlen(value) + 1;
    text(value);
}

static void number(const char *key, u32 type, u64 value) {
    text(key);
    *next++ = type;
    *next++ = (u32)value;
    if (type != boolean) *next++ = (u32)(value >> 32);
}

static int send(u32 *root) {
    end(root);
    outgoing.h.size = sizeof(Header) + (u32)(next - outgoing.words) * 4;
    return mach_msg(&outgoing, send_msg, outgoing.h.size, 0, 0, 0, 0);
}

static int receive(u32 port, u32 id) {
    if (mach_msg(&incoming, receive_msg | receive_timeout, 0, sizeof incoming, port, 1000, 0)) return 0;
    Header h = incoming.h;
    return h.local == port && !h.remote && !(h.bits & complex) && h.id == id &&
           h.size >= sizeof(Header) + 20 && h.size <= sizeof incoming && h.size % 4 == 0 &&
           incoming.words[0] == xpc_magic && incoming.words[1] == version &&
           incoming.words[2] == dictionary && incoming.words[3] == h.size - sizeof(Header) - 16;
}

static int open_connection(u32 server, u32 connection, u32 callback) {
    begin(server, wint, 0);
    outgoing.h.bits |= complex;
    *next++ = 2;
    descriptor(connection, move_receive);
    descriptor(callback, make_send);
    u32 *root = body(2);
    field("lp", "[C:1]");
    number("mx", boolean, 1);
    return send(root);
}

static int channel(u32 port, u64 cid, const char *service, const char *label) {
    begin(port, oneway, 0);
    u32 *root = body(4);
    number("bsxpc_CIDr", boolean, 0);
    number("bsxpc_CID", unsigned_int, cid);
    text("bsxpc_context");
    u32 *context = dict(2);
    field("bsx_class", "BSXPCCoder");
    text("message");
    u32 *message = dict(2);
    field("s", service);
    field("lp", label);
    end(message);
    end(context);
    field("bsxpc", "connect");
    return send(root);
}

static int command(u32 port, u64 cid, const char *key, const char *value, u32 reply_port) {
    begin(port, reply_port ? request : oneway, reply_port);
    u32 *root = body(3);
    number("bsxpc_CIDr", boolean, 0);
    number("bsxpc_CID", unsigned_int, cid);
    field(key, value);
    return send(root);
}

static int matches(u32 *root) {
    end(root);
    u32 count = (u32)(next - outgoing.words);
    if (incoming.h.size != sizeof(Header) + count * 4) return 0;
    for (u32 i = 0; i < count; ++i)
        if (incoming.words[i] != outgoing.words[i]) return 0;
    return 1;
}

static int initialized(u32 port, u64 cid) {
    if (!receive(port, reply)) return 0;
    begin(0, reply, 0);
    u32 *root = body(3);
    number("error", signed_int, 0);
    number("bsxpc_CID", unsigned_int, cid);
    number("bsxpc_CIDr", boolean, 1);
    return matches(root);
}

static int invalidated(u32 port, u64 cid) {
    if (!receive(port, oneway)) return 0;
    begin(0, oneway, 0);
    u32 *root = body(3);
    field("bsxpc", "invalidate");
    number("bsxpc_CID", unsigned_int, cid);
    number("bsxpc_CIDr", boolean, 1);
    return matches(root);
}

int main(void) {
    const u64 support = 0x1234567800000001ul, workspace = 0x8765432100000002ul;
    u32 task = mach_task_self_, server = 0, connection = 0, callback = 0;
    if (bootstrap_look_up(bootstrap_port, "com.apple.frontboard.systemappservices", &server) || !server) return 1;
    if (mach_port_allocate(task, receive_right, &connection) ||
        mach_port_insert_right(task, connection, connection, make_send)) return 2;
    if (mach_port_allocate(task, receive_right, &callback)) return 3;
    u32 once = mach_reply_port();
    if (!once || open_connection(server, connection, callback)) return 4;

    begin(connection, oneway, 0);
    u32 *root = body(1);
    field("bsxpc", "activate");
    if (send(root)) return 5;
    if (channel(connection, support, "com.apple.uis.applicationSupportService", "[C:1-1]")) return 6;
    if (command(connection, support, "bsxpc_SEL", "initializeClientWithParameters:completion:", once)) return 7;
    if (!initialized(once, support)) return 8;
    if (command(connection, support, "bsxpc", "invalidate", 0)) return 9;
    if (channel(connection, workspace, "com.apple.frontboard.workspace-service", "[C:1-2]")) return 10;
    // Failing a different service must not invalidate the workspace.
    if (channel(connection, 3, "org.iuwp.unavailable", "[C:1-3]") || !invalidated(callback, 3)) return 15;
    if (command(connection, workspace, "bsxpc_SEL", "handshakeWithRemnants:", 0)) return 11;
    if (!receive(callback, oneway)) return 12;

    // Send just the inline scene dictionary to the host test for independent decoding.
    u32 size = incoming.h.size - sizeof(Header);
    if (write(1, incoming.words, size) != size) return 13;
    if (command(connection, workspace, "bsxpc_SEL", "handshakeWithRemnants:", 0)) return 16;
    if (mach_msg(&incoming, receive_msg | receive_timeout, 0, sizeof incoming, callback, 0, 0)
        != 0x10004003) return 17; // MACH_RCV_TIMED_OUT, no duplicate create
    if (mach_port_mod_refs(task, once, receive_right, -1) ||
        mach_port_mod_refs(task, callback, receive_right, -1) ||
        mach_port_deallocate(task, connection) || mach_port_deallocate(task, server)) return 14;
    return 0;
}
