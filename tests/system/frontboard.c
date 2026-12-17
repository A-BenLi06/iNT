// Exercise UIKit's FrontBoard and BackBoard HID connections through Apple's libSystem.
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
typedef struct { u32 server, port, callback, reply_port; } Connection;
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

static int open_connection(Connection *c, const char *service, const char *label, _Bool multiplex) {
    u32 task = mach_task_self_;
    if (bootstrap_look_up(bootstrap_port, service, &c->server) || !c->server) return 1;
    if (mach_port_allocate(task, receive_right, &c->port) ||
        mach_port_insert_right(task, c->port, c->port, make_send)) return 2;
    if (mach_port_allocate(task, receive_right, &c->callback)) return 3;
    c->reply_port = mach_reply_port();
    if (!c->reply_port) return 4;
    begin(c->server, wint, 0);
    outgoing.h.bits |= complex;
    *next++ = 2;
    descriptor(c->port, move_receive);
    descriptor(c->callback, make_send);
    u32 *root = body(2);
    field("lp", label);
    number("mx", boolean, multiplex);
    if (send(root)) return 4;
    begin(c->port, oneway, 0);
    root = body(1);
    field("bsxpc", "activate");
    return send(root) ? 5 : 0;
}

static int close_connection(const Connection *c) {
    u32 task = mach_task_self_;
    return mach_port_mod_refs(task, c->reply_port, receive_right, -1) ||
           mach_port_mod_refs(task, c->callback, receive_right, -1) ||
           mach_port_deallocate(task, c->port) || mach_port_deallocate(task, c->server);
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

static int observe(const Connection *hid, u64 cid, _Bool enabled) {
    begin(hid->port, request, hid->reply_port);
    u32 *root = body(4);
    number("bsxpc_CIDr", boolean, 0);
    number("bsxpc_CID", unsigned_int, cid);
    number("1", boolean, enabled);
    field("bsxpc_SEL", "setObservesDeferringChanges:");
    if (send(root) || !receive(hid->reply_port, reply)) return 0;

    // The HID observer acknowledges the selector with just the reversed CID.
    begin(0, reply, 0);
    root = body(2);
    number("bsxpc_CID", unsigned_int, cid);
    number("bsxpc_CIDr", boolean, 1);
    return matches(root);
}

static int keyboards(const Connection *hid, u64 cid, _Bool enabled) {
    begin(hid->port, request, hid->reply_port);
    u32 *root = body(4);
    number("bsxpc_CIDr", boolean, 0);
    number("bsxpc_CID", unsigned_int, cid);
    number("1", boolean, enabled);
    field("bsxpc_SEL", "setObservingUsableKeyboardConnections:");
    if (send(root) || !receive(hid->reply_port, reply)) return 0;
    begin(0, reply, 0);
    root = body(3);
    number("bsxpc_CID", unsigned_int, cid);
    number("bsxpc_CIDr", boolean, 1);
    text("BSXPCReturnValue");
    *next++ = 0xe000; // XPC array
    *next++ = sizeof(u32);
    *next++ = 0;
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

static int empty(u32 port) {
    return mach_msg(&incoming, receive_msg | receive_timeout, 0, sizeof incoming, port, 0, 0)
        == 0x10004003; // MACH_RCV_TIMED_OUT
}

int main(void) {
    const u64 support = 0x1234567800000001ul, workspace = 0x8765432100000002ul;
    Connection board = {0}, hid = {0};
    int error = open_connection(&board, "com.apple.frontboard.systemappservices", "[C:1]", 1);
    if (error) return error;
    if (channel(board.port, support, "com.apple.uis.applicationSupportService", "[C:1-1]")) return 6;

    // Both live connections use the same child ID. Closing the FrontBoard
    // channel must leave the HID subscription addressable on its own port.
    error = open_connection(&hid, "com.apple.backboard.hid-services.xpc", "[C:2]", 0);
    if (error) return 17 + error;
    if (channel(hid.port, support, "BKHIDEventDeliveryObserver", "[C:2-1]")) return 23;
    if (!observe(&hid, support, 1)) return 24;
    if (command(board.port, support, "bsxpc_SEL", "initializeClientWithParameters:completion:", board.reply_port)) return 7;
    if (!initialized(board.reply_port, support)) return 8;
    if (command(board.port, support, "bsxpc", "invalidate", 0)) return 9;
    if (channel(hid.port, workspace, "BKHIDEventDeliveryManager", "[C:2-2]") || !empty(hid.callback)) return 27;
    if (!observe(&hid, support, 0)) return 25;
    if (command(hid.port, support, "bsxpc", "invalidate", 0)) return 28;
    if (channel(hid.port, 3, "BKHIDEventDeliveryObserver", "[C:2-3]") ||
        !observe(&hid, 3, 1) || !empty(hid.callback)) return 29;
    if (channel(hid.port, 4, "BKKeyboardService", "[C:2-4]") || !empty(hid.callback)) return 30;
    if (!keyboards(&hid, 4, 1) || !keyboards(&hid, 4, 0)) return 34;
    if (channel(hid.port, 5, "BKKeyboardService", "[C:2-5]") || !invalidated(hid.callback, 5)) return 31;
    if (command(hid.port, 4, "bsxpc", "invalidate", 0)) return 32;
    if (channel(hid.port, 6, "BKKeyboardService", "[C:2-6]") ||
        !observe(&hid, 3, 0) || !empty(hid.callback)) return 33;
    if (close_connection(&hid)) return 26;

    if (channel(board.port, workspace, "com.apple.frontboard.workspace-service", "[C:1-2]")) return 10;
    // Failing a different service must not invalidate the workspace.
    if (channel(board.port, 3, "org.iuwp.unavailable", "[C:1-3]") || !invalidated(board.callback, 3)) return 15;
    if (command(board.port, workspace, "bsxpc_SEL", "handshakeWithRemnants:", 0)) return 11;
    if (!receive(board.callback, oneway)) return 12;

    // Send just the inline scene dictionary to the host test for independent decoding.
    u32 size = incoming.h.size - sizeof(Header);
    if (write(1, incoming.words, size) != size) return 13;
    if (command(board.port, workspace, "bsxpc_SEL", "handshakeWithRemnants:", 0)) return 16;
    if (!empty(board.callback)) return 17; // no duplicate create
    if (close_connection(&board)) return 14;
    return 0;
}
