#include "calls.h"

static int same(const char *left, const char *right) {
    while (*left && *left == *right) { ++left; ++right; }
    return *left == *right;
}

static unsigned bootstrap(unsigned task, unsigned reply) {
    unsigned m[32] = {0x1513, 36, task, reply, 0, 3409, 0, 1, 4};
    if (call(-31, (word)m, 3, 36, sizeof m, reply, 0) ||
        m[5] != 3509 || m[6] != 1 || m[9] != (17u << 16)) return ~0u;
    return m[7];
}

static int set_bootstrap(unsigned task, unsigned reply, unsigned port) {
    unsigned m[32] = {0x80001513, 52, task, reply, 0, 3410, 1, port, 0, 19u << 16, 0, 1, 4};
    return !call(-31, (word)m, 3, 52, sizeof m, reply, 0) && m[5] == 3510 && !m[8];
}

static int set_registered(unsigned task, unsigned reply, unsigned port) {
    unsigned m[32] = {0x80001513, 64, task, reply, 0, 3403, 3,
                      port, 0, 19u << 16, 0, 0, 19u << 16, 0, 0, 19u << 16};
    return !call(-31, (word)m, 3, 64, sizeof m, reply, 0) && m[5] == 3503 && !m[8];
}

static unsigned registered(unsigned task, unsigned reply) {
    unsigned m[32] = {0x1513, 24, task, reply, 0, 3404};
    if (call(-31, (word)m, 3, 24, sizeof m, reply, 0) || m[5] != 3504 ||
        m[1] != 64 || m[6] != 3 || m[9] != (17u << 16) || m[10] || m[13]) return ~0u;
    return m[7];
}

enum { audit_trailer = 3u << 24 };

static int boot_audit(const unsigned *message, unsigned pid, unsigned uid, unsigned gid) {
    if (message[1] != 28) return 0;
    const unsigned *trailer = message + 28 / sizeof(unsigned);
    return trailer[0] == 0 && trailer[1] == 52 &&
           trailer[3] == uid && trailer[4] == gid && trailer[5] == ~0u &&
           trailer[6] == uid && trailer[7] == gid && trailer[8] == uid && trailer[9] == gid &&
           trailer[10] == pid && !trailer[11];
}

enum { child_uid = 501, child_gid = 20, advisory_group = 80 };
struct posix_credentials {
    unsigned flags, uid, gid, count, groups[16], gmuid;
    char login[256];
};
_Static_assert(sizeof(struct posix_credentials) == 340, "Darwin POSIX credentials ABI");

static long spawn_boot_child(unsigned *pid, word *desc, char **argv) {
    return call(244, (word)pid, (word)"/sbin/boot-ipc-child", (word)desc, (word)argv, 0, 0);
}

static void prepare_credentials(word *desc, word *attr, struct posix_credentials *cred, word size) {
    desc[0] = size;
    desc[1] = (word)attr;
    desc[12] = sizeof *cred;
    desc[13] = (word)cred;
    attr[size / sizeof(word) - 3] = (word)cred;
}

static int check_child_credentials(unsigned pid) {
    if (call(24, 0, 0, 0, 0, 0, 0) != child_uid || call(25, 0, 0, 0, 0, 0, 0) != child_uid ||
        call(47, 0, 0, 0, 0, 0, 0) != child_gid || call(43, 0, 0, 0, 0, 0, 0) != child_gid ||
        call(81, 0, 0, 0, 0, 0, 0) != pid || call(310, 0, 0, 0, 0, 0, 0) != pid) return 20;
    unsigned groups[3] = {0, 0, 99};
    if (call(79, 0, 0, 0, 0, 0, 0) != 2 || call(79, 1, (word)groups, 0, 0, 0, 0) != -22 ||
        call(79, 2, 1, 0, 0, 0, 0) != -14 || call(79, 3, (word)groups, 0, 0, 0, 0) != 2 ||
        groups[0] != child_gid || groups[1] != advisory_group || groups[2] != 99) return 21;
    char login[16];
    if (call(49, (word)login, sizeof login, 0, 0, 0, 0) || !same(login, "boot-audit") ||
        call(23, 0, 0, 0, 0, 0, 0) != -1 || call(181, 0, 0, 0, 0, 0, 0) != -1 ||
        call(80, 2, (word)groups, 0, 0, 0, 0) != -1) return 22;

    static word attr[32], desc[18];
    static struct posix_credentials cred = {.flags = 0x30000};
    prepare_credentials(desc, attr, &cred, sizeof attr);
    unsigned denied = 0;
    char *argv[] = {"boot-ipc-child", 0};
    return spawn_boot_child(&denied, desc, argv) == -1 && !denied ? 0 : 23;
}

int main(int argc, char **args, char **env) {
    const unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    const unsigned reply = call(-26, 0, 0, 0, 0, 0, 0);
    const unsigned pid = call(20, 0, 0, 0, 0, 0, 0);
    unsigned current = bootstrap(task, reply);
    if (current == ~0u) return 1;
    if (pid > 1) {
        int use_credentials = argc == 2 && same(args[1], "credentials");
        int via_slot = use_credentials || (argc == 2 && same(args[1], "registered"));
        if (use_credentials) {
            int error = check_child_credentials(pid);
            if (error) return error;
        }
        if (via_slot) {
            if (current) return 12;
            current = registered(task, reply);
        } else if (registered(task, reply)) return 13;
        unsigned type = 0;
        if (!current || call(-76, task, current, (word)&type, 0, 0, 0) || type != (1u << 16) ||
            call(39, 0, 0, 0, 0, 0, 0) != 1) return 2;
        // A process ID in the Mach body must never select the sender.
        unsigned request[32] = {0x1513, 28, current, reply, 0, 780, 1};
        if (call(-31, (word)request, audit_trailer | 0x103, 28, sizeof request, reply, 3000) ||
            request[5] != 781 || request[6] != pid + 80) return 3;
        if (!boot_audit(request, 1, 0, 0)) return 18;
        if (call(-18, task, current, 0, 0, 0, 0)) return 4;
        if (via_slot) {
            if (!set_registered(task, reply, 0) || registered(task, reply)) return 14;
        } else if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 4;
        return 37;
    }

    const char *mode = env[0] ? env[0] : "";
    int use_credentials = same(mode, "BOOT_CREDENTIALS=accepted");
    int deny_parent = same(mode, "BOOT_CREDENTIALS=unverified");
    int deny_child = same(mode, "BOOT_CREDENTIALS=untrusted-child");
    int use_registered = use_credentials || same(mode, "BOOT_REGISTERED=1");
    static word attr[32] = {0x400}, desc[18]; // POSIX_SPAWN_SETSID
    static struct posix_credentials cred = {0xf0000, child_uid, child_gid, 2,
                                     {child_gid, advisory_group}, ~0u - 100u, "boot-audit"};
    prepare_credentials(desc, attr, &cred, sizeof attr);
    char *argv[] = {"boot-ipc-child", use_credentials ? "credentials" : use_registered ? "registered" : 0, 0};
    if (deny_parent || deny_child) {
        unsigned child = 0;
        long expected = deny_parent ? -1 : -13;
        return spawn_boot_child(&child, desc, argv) == expected && !child ? 0 : 24;
    }
    if (use_credentials) {
        unsigned denied = 0;
        attr[29] = 0;
        if (spawn_boot_child(&denied, desc, argv) != -22 || denied) return 25;
        attr[29] = (word)&cred;
        desc[12]--;
        if (spawn_boot_child(&denied, desc, argv) != -34 || denied) return 26;
        desc[12]++;
        cred.uid = 0;
        if (spawn_boot_child(&denied, desc, argv) != -1 || denied) return 27;
        cred.uid = child_uid;
        cred.gmuid = ~0u;
        if (spawn_boot_child(&denied, desc, argv) != -45 || denied) return 33;
        cred.gmuid = child_uid;
        if (spawn_boot_child(&denied, desc, argv) != -45 || denied) return 34;
        cred.gmuid = ~0u - 100u;
        cred.groups[1] = 0;
        if (spawn_boot_child(&denied, desc, argv) != -22 || denied) return 28;
        cred.groups[1] = advisory_group;
        cred.flags |= 1;
        if (spawn_boot_child(&denied, desc, argv) != -45 || denied) return 29;
        cred.flags &= ~1u;
        attr[8] = 0x8000; // Resource flags remain unsupported.
        if (spawn_boot_child(&denied, desc, argv) != -45 || denied) return 30;
        attr[8] = 0;
        static char conclave[128] = "test";
        attr[31] = (word)conclave;
        desc[16] = sizeof conclave;
        desc[17] = (word)conclave;
        if (spawn_boot_child(&denied, desc, argv) != -45 || denied) return 31;
        attr[31] = desc[16] = desc[17] = 0;
    }

    unsigned receive;
    if (current || registered(task, reply)) return 5;
    if (use_registered) {
        // Guarded, strict, immovable receive right. Only the send right crosses tasks.
        unsigned opts[4] = {0xb3, 128, 0, 0};
        if (call(-24, task, (word)opts, 42, (word)&receive, 0, 0) ||
            !set_registered(task, reply, receive)) return 15;
    } else if (call(-16, task, 1, (word)&receive, 0, 0, 0) ||
               call(-21, task, receive, receive, 20, 0, 0) || !set_bootstrap(task, reply, receive)) return 5;
    if (call(-18, task, receive, 0, 0, 0, 0)) return 5;
    for (unsigned expected = 2; expected < 4; ++expected) {
        unsigned child = 0, status;
        if (use_credentials && expected == 3) {
            attr[29] = 0;
            prepare_credentials(desc, attr, &cred, 248); // Published XNU layout.
        }
        if (spawn_boot_child(&child, use_credentials ? desc : 0, argv) || child != expected) return 6;
        if (use_credentials && (call(24, 0, 0, 0, 0, 0, 0) || call(47, 0, 0, 0, 0, 0, 0))) return 32;
        unsigned request[32] = {0};
        if (call(-31, (word)request, audit_trailer | 0x102, 0, sizeof request, receive, 3000) ||
            request[2] == 0 || request[3] != receive || request[5] != 780 || request[6] != 1) return 7;
        if (!boot_audit(request, child, use_credentials ? child_uid : 0,
                        use_credentials ? child_gid : 0)) return 19;
        unsigned response[] = {18, 28, request[2], 0, 0, 781, child + 80};
        if (call(-31, (word)response, 1, 28, 0, 0, 0) ||
            !call(-31, (word)response, 1, 28, 0, 0, 0)) return 8;
        if (call(7, child, (word)&status, 0, 0, 0, 0) != child ||
            status != (37 << 8) || call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 9;
    }
    if (use_registered) {
        if (!set_registered(task, reply, 0) || registered(task, reply) || bootstrap(task, reply) ||
            call(-42, task, receive, 42, 0, 0, 0)) return 16;
        return output(1, "registered IPC OK\n", 18) == 18 ? 0 : 17;
    }
    if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 10;
    return output(1, "boot IPC OK\n", 12) == 12 ? 0 : 11;
}
