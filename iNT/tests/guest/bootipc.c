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
           trailer[10] == pid && !trailer[11] && trailer[12];
}

static int audited_status(unsigned pid, const unsigned token[8], int expected) {
    unsigned status = 0;
    return call(170, pid, 0, (word)&status, sizeof status, (word)token, 0) == expected &&
        status == (expected ? 0 : 0x24000003);
}

enum { dirty_track = 1, dirty_set = 2, dirty_get = 3 };
static long dirty_control(unsigned pid, unsigned operation, unsigned value) {
    return call(336, 8, pid, operation, value, 0, 0);
}

static long memory_status(unsigned pid, unsigned *state) {
    struct { unsigned pid; int priority; word user_data; int limit; unsigned state; } info;
    long result = call(440, 1, pid, 0, (word)&info, sizeof info, 0);
    if (result == sizeof info) {
        if (info.pid != pid) return -22;
        *state = info.state;
    }
    return result;
}

static int check_dirty_lifecycle(unsigned pid, int after_exec) {
    unsigned state;
    if (memory_status(pid, &state) != -1) return 0;
    if (dirty_control(1, dirty_get, 0) != -3) return 0;
    if (after_exec) {
        return dirty_control(pid, dirty_get, 0) == 5 &&
            !dirty_control(pid, dirty_set, 0) && dirty_control(pid, dirty_set, 0) == -37 &&
            dirty_control(pid, dirty_get, 0) == 1;
    }
    return !dirty_control(pid, dirty_get, 0) && dirty_control(pid, dirty_set, 1) == -22 &&
        !dirty_control(pid, dirty_track, 0) && dirty_control(pid, dirty_track, 3) == -45 &&
        !dirty_control(pid, dirty_get, 0) && !dirty_control(pid, dirty_track, 1) &&
        !dirty_control(pid, dirty_track, 1) && dirty_control(pid, dirty_get, 0) == 1 &&
        !dirty_control(pid, dirty_set, 1) && dirty_control(pid, dirty_set, 1) == -37 &&
        dirty_control(pid, dirty_get, 0) == 5;
}

enum { child_uid = 501, child_gid = 20, advisory_group = 80 };
struct posix_credentials {
    unsigned flags, uid, gid, count, groups[16], gmuid;
    char login[256];
};
_Static_assert(sizeof(struct posix_credentials) == 340, "Darwin POSIX credentials ABI");

static long spawn_boot_child(unsigned *pid, word *desc, const volatile void *argv) {
    return call(244, (word)pid, (word)"/sbin/boot-ipc-child", (word)desc, (word)argv, 0, 0);
}

static long replace_boot_child(const char *mode, int setexec) {
    const char *volatile argv[] = {"boot-ipc-child", mode, 0};
    if (!setexec)
        return call(59, (word)"/sbin/boot-ipc-child", (word)argv, 0, 0, 0, 0);
    static unsigned attr[64] = {0x40}; // POSIX_SPAWN_SETEXEC
    static word desc[18];
    desc[0] = sizeof attr;
    desc[1] = (word)attr;
    return spawn_boot_child(0, desc, argv);
}

static void prepare_credentials(word *desc, word *attr, struct posix_credentials *cred, word size) {
    desc[0] = size;
    desc[1] = (word)attr;
    desc[12] = sizeof *cred;
    desc[13] = (word)cred;
    attr[size / sizeof(word) - 3] = (word)cred;
}

static int check_child_credentials(unsigned pid) {
    unsigned audit[8], after[8];
    if (!task_audit_token(audit) || audit[0] != ~0u || audit[1] != child_uid || audit[2] != child_gid ||
        audit[3] != child_uid || audit[4] != child_gid || audit[5] != pid || audit[6] || !audit[7]) return 20;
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
    if (!task_audit_token(after)) return 22;
    for (unsigned i = 0; i < 8; ++i) if (audit[i] != after[i]) return 22;

    static word attr[32], desc[18];
    static struct posix_credentials cred = {.flags = 0x30000};
    prepare_credentials(desc, attr, &cred, sizeof attr);
    unsigned denied = 0;
    char *argv[] = {"boot-ipc-child", 0};
    return spawn_boot_child(&denied, desc, argv) == -1 && !denied ? 0 : 23;
}

enum { darwin_role = 6, ui_focal = 1 };

static int foreground_child(int after_exec) {
    unsigned pid = call(20, 0, 0, 0, 0, 0, 0);
    if (call(100, darwin_role, pid, 0, 0, 0, 0) != ui_focal) return 40;

    word registration[7] = {56, 0, 0, 64, 16};
    const unsigned interactive_qos = 0x20ff;
    if (call(366, (word)foreground_child, (word)foreground_child, 16384,
             (word)registration, sizeof registration, 0) < 0 ||
        registration[2] != interactive_qos) return 41;
    unsigned self = call(-27, 0, 0, 0, 0, 0, 0);
    if (call(478, 0x20, self, 0, 0, 0, 0) != interactive_qos) return 42;
    if (after_exec) return 37;

    char *volatile argv[3];
    argv[0] = "boot-ipc-child";
    argv[1] = "foreground-exec";
    argv[2] = 0;
    return call(59, (word)"/sbin/boot-ipc-child", (word)argv, 0, 0, 0, 0) < 0 ? 43 : 44;
}

static int foreground_parent(const char *mode) {
    static word attr[32] = {0x80, [4] = 0x100ul << 32, [11] = ui_focal}, desc[18];
    desc[0] = sizeof attr;
    desc[1] = (word)attr;
    char *volatile argv[3];
    argv[0] = "boot-ipc-child";
    argv[1] = "foreground";
    argv[2] = 0;
    unsigned child = 0, status;
    if (same(mode, "BOOT_FOREGROUND=unverified"))
        return spawn_boot_child(&child, desc, argv) == -1 && !child ? 0 : 45;
    if (same(mode, "BOOT_FOREGROUND=untrusted-child"))
        return spawn_boot_child(&child, desc, argv) == -13 && !child ? 0 : 46;

    attr[11] = 0x20000000000ul | ui_focal; // Unimplemented thread threshold.
    if (spawn_boot_child(&child, desc, argv) != -45 || child) return 47;
    attr[11] = 0x80; // Unknown role.
    if (spawn_boot_child(&child, desc, argv) != -45 || child) return 48;
    attr[11] = ui_focal;
    attr[8] = 0x8000; // Requires actual Jetsam accounting.
    if (spawn_boot_child(&child, desc, argv) != -45 || child) return 49;
    attr[8] = 0;
    static char conclave[128] = "test";
    attr[31] = (word)conclave;
    desc[16] = sizeof conclave;
    desc[17] = (word)conclave;
    if (spawn_boot_child(&child, desc, argv) != -45 || child) return 50;
    attr[31] = desc[16] = desc[17] = 0;

    for (unsigned expected = 2; expected <= 3; ++expected) {
        if (expected == 3) {
            desc[0] = 248; // Published XNU layout. Let the APP_DEFAULT role default.
            attr[11] = 0;
        }
        if (spawn_boot_child(&child, desc, argv) || child != expected) return 51;
        if (call(100, darwin_role, child, 0, 0, 0, 0) != ui_focal ||
            call(100, darwin_role, 0, 0, 0, 0, 0)) return 52;
        if (call(37, child, 19, 0, 0, 0, 0) ||
            call(7, child, (word)&status, 0, 0, 0, 0) != child) return 53;
        if (status != (37 << 8)) return status >> 8 ? status >> 8 : 54;
        if (call(100, darwin_role, child, 0, 0, 0, 0) != -3) return 55;
    }
    static const char success[] = "foreground policy OK\n";
    return output(1, success, sizeof success - 1) == sizeof success - 1 ? 0 : 56;
}

static int port_limit_child(unsigned task, int limited) {
    unsigned pid = call(20, 0, 0, 0, 0, 0, 0);
    if (dirty_control(pid, dirty_get, 0) ||
        (limited && (dirty_control(pid, dirty_track, 1) || dirty_control(pid, dirty_set, 1)))) return 66;
    unsigned port;
    for (unsigned i = 0; i < 12; ++i) {
        // Failed copyout never adds an entry, and a destroyed receive name
        // frees its space even after the task has allocated many names.
        if (call(-16, task, 1, 1, 0, 0, 0) != 1 ||
            call(-16, task, 1, (word)&port, 0, 0, 0) ||
            call(-25, task, port, 0, 0, 0, 0)) return 66;
    }
    unsigned first = 0;
    for (unsigned i = 0; i <= 4096; ++i) {
        port = ~0u;
        long result = call(-16, task, 1, (word)&port, 0, 0, 0);
        if (limited && (result || i == 16)) return 67; // The hard policy must have killed us.
        if (!result && port != ~0u) {
            if (!i) first = port;
            continue;
        }
        if (result != 6 || i < 32 || port != ~0u ||
            call(-16, task, 1, (word)&port, 0, 0, 0) != 6 || port != ~0u) return 68;
        if (call(-25, task, first, 0, 0, 0, 0) ||
            call(-16, task, 1, (word)&port, 0, 0, 0) || port == ~0u || port == first) return 69;
        return 37;
    }
    return 70;
}

static int port_limit_parent(const char *mode) {
    static unsigned attr[64] = {[0x88 / sizeof(unsigned)] = 6};
    word desc[18] = {sizeof attr, (word)attr};
    char *volatile argv[3];
    argv[0] = "boot-ipc-child";
    argv[1] = "port-limited";
    argv[2] = 0;
    unsigned child = 0, status;
    if (same(mode, "BOOT_PORT_LIMIT=unverified"))
        return spawn_boot_child(&child, desc, argv) == -1 && !child ? 0 : 71;
    if (same(mode, "BOOT_PORT_LIMIT=untrusted-child"))
        return spawn_boot_child(&child, desc, argv) == -13 && !child ? 0 : 72;

    attr[0x84 / sizeof(unsigned)] = 3; // Soft notification is unsupported.
    if (spawn_boot_child(&child, desc, argv) != -45 || child) return 73;
    attr[0x84 / sizeof(unsigned)] = 0;
    if (spawn_boot_child(&child, desc, argv) || child != 2 ||
        call(7, child, (word)&status, 0, 0, 0, 0) != child || status != 9 ||
        dirty_control(child, dirty_get, 0) != -3) return 74;
    argv[1] = "port-default";
    if (spawn_boot_child(&child, 0, argv) || child != 3 ||
        call(7, child, (word)&status, 0, 0, 0, 0) != child || status != (37 << 8)) return 75;
    static const char success[] = "port hard limit OK\n";
    return output(1, success, sizeof success - 1) == sizeof success - 1 ? 0 : 76;
}

int main(int argc, char **args, char **env) {
    const unsigned task = call(-28, 0, 0, 0, 0, 0, 0);
    const unsigned reply = call(-26, 0, 0, 0, 0, 0, 0);
    const unsigned pid = call(20, 0, 0, 0, 0, 0, 0);
    if (pid > 1 && argc == 2) {
        if (same(args[1], "foreground")) return foreground_child(0);
        if (same(args[1], "foreground-exec")) return foreground_child(1);
        if (same(args[1], "port-limited")) return port_limit_child(task, 1);
        if (same(args[1], "port-default")) return port_limit_child(task, 0);
    }
    const char *mode = env[0] ? env[0] : "";
    if (pid == 1 && (same(mode, "BOOT_FOREGROUND=accepted") || same(mode, "BOOT_FOREGROUND=unverified") ||
                     same(mode, "BOOT_FOREGROUND=untrusted-child"))) return foreground_parent(mode);
    if (pid == 1 && (same(mode, "BOOT_PORT_LIMIT=accepted") || same(mode, "BOOT_PORT_LIMIT=unverified") ||
                     same(mode, "BOOT_PORT_LIMIT=untrusted-child"))) return port_limit_parent(mode);
    unsigned current = bootstrap(task, reply);
    if (current == ~0u) return 1;
    word key = (word)"/boot-ipc";
    long fd = call(266, key, pid == 1 ? 0xa02 : 0, 0644, 0, 0, 0);
    if (fd < 0 || (pid == 1 && call(201, fd, 4, 0, 0, 0, 0))) return 28;
    long view = call(197, 0, 16384, pid == 1 ? 3 : 1, 1, fd, 0);
    if (view <= 0 || call(6, fd, 0, 0, 0, 0, 0)) return 30;
    volatile unsigned *shared = (volatile unsigned*)view;
    if (pid > 1 && *shared != pid) return 31;
    if (pid > 1) {
        const char *child_mode = argc == 2 ? args[1] : "";
        if (same(child_mode, "bootstrap-detached")) return !current && !registered(task, reply) ? 37 : 81;
        int after_credentials_exec = same(child_mode, "credentials-exec");
        int after_registered_exec = same(child_mode, "bootstrap-executed-registered");
        int after_bootstrap_exec = after_registered_exec || same(child_mode, "bootstrap-executed");
        int after_exec = after_credentials_exec || after_bootstrap_exec;
        int use_credentials = after_credentials_exec || same(child_mode, "credentials");
        int paired = same(child_mode, "registered-pair");
        unsigned secondary = paired ? current : 0;
        int via_slot = use_credentials || after_registered_exec || paired || same(child_mode, "registered");
        if (use_credentials) {
            int error = check_child_credentials(pid);
            if (error) return error;
            if (!check_dirty_lifecycle(pid, after_exec)) return 77;
        }
        if (via_slot) {
            if (!!current != paired) return 12;
            current = registered(task, reply);
            if (paired && secondary == current) return 89;
        } else if (registered(task, reply)) return 13;
        unsigned type = 0;
        if (!current || call(-76, task, current, (word)&type, 0, 0, 0) || type != (1u << 16) ||
            call(39, 0, 0, 0, 0, 0, 0) != 1) return 2;
        // A process ID in the Mach body must never select the sender.
        unsigned request[32] = {0x1513, 28, current, reply, 0, after_exec ? 782u : 780u, 1};
        if (call(-31, (word)request, audit_trailer | 0x103, 28, sizeof request, reply, 3000) ||
            request[5] != 781 || request[6] != pid + 80) return 3;
        if (!boot_audit(request, 1, 0, 0)) return 18;
        if (use_credentials && !audited_status(1, request + 12, -3)) return 57;
        if (use_credentials && !after_exec) {
            char *volatile argv[3];
            argv[0] = "boot-ipc-child";
            argv[1] = "credentials-exec";
            argv[2] = 0;
            if (call(59, (word)"/sbin/missing", (word)argv, 0, 0, 0, 0) != -2) return 58;
            call(59, (word)"/sbin/boot-ipc-child", (word)argv, 0, 0, 0, 0);
            return 59;
        }
        if (same(child_mode, "bootstrap-exec")) {
            const char *volatile argv[] = {"boot-ipc-child", "bootstrap-executed", 0};
            if (call(59, (word)"/sbin/missing", (word)argv, 0, 0, 0, 0) != -2 ||
                bootstrap(task, reply) != current) return 82;
            unsigned local = 0;
            if (call(-16, task, 1, (word)&local, 0, 0, 0) ||
                call(-21, task, local, local, 20, 0, 0) || !set_bootstrap(task, reply, local)) return 83;
            if (replace_boot_child("bootstrap-executed", pid == 3) != -45 ||
                bootstrap(task, reply) != local || !set_bootstrap(task, reply, current)) return 84;
            if (pid == 3) {
                const char *next = "bootstrap-executed-registered";
                if (!set_registered(task, reply, current) || replace_boot_child(next, 1) != -45 ||
                    !set_bootstrap(task, reply, 0) || registered(task, reply) != current) return 88;
                replace_boot_child(next, 1);
            } else replace_boot_child("bootstrap-executed", 0);
            return 85;
        }
        if (after_bootstrap_exec) {
            int cleared = after_registered_exec ? set_registered(task, reply, 0) : set_bootstrap(task, reply, 0);
            if (!cleared || bootstrap(task, reply) || registered(task, reply)) return 86;
            // Keep the visible send reference live. The new image must still
            // start with an empty task slot and no inherited connection.
            replace_boot_child("bootstrap-detached", 0);
            return 87;
        }
        if (!use_credentials) {
            word base = 0;
            if (call(-10, task, (word)&base, 16384, 3, 0, 0)) return 21;
            unsigned make[32] = {0x80001513,68,task,reply,0,4817,1,0,0,19u<<16,0,1,
                                 16384,0,(unsigned)base,(unsigned)(base >> 32),0x400001};
            if (call(-31, (word)make, 3, 68, sizeof make, reply, 0) || make[1] != 56) return 22;
            // When both slots are populated the second request must arrive
            // on the bootstrap receive right, independent of the first.
            unsigned send[32] = {0x80001513,40,paired ? secondary : current,reply,0,784,1,make[7],0,19u<<16};
            if (call(-31, (word)send, 0x103, 40, sizeof send, reply, 3000) || send[5] != 783) return 23;
            // Publish only after the parent has mapped the entry.
            *(volatile unsigned*)base = pid;
        }
        if (paired && (call(-18, task, secondary, 0, 0, 0, 0) ||
            !set_bootstrap(task, reply, 0) || bootstrap(task, reply))) return 90;
        if (call(-18, task, current, 0, 0, 0, 0)) return 4;
        if (via_slot) {
            if (!set_registered(task, reply, 0) || registered(task, reply)) return 14;
        } else if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 4;
        return 37;
    }

    int use_credentials = same(mode, "BOOT_CREDENTIALS=accepted");
    int use_bootstrap_exec = same(mode, "BOOT_BOOTSTRAP_EXEC=1");
    int deny_parent = same(mode, "BOOT_CREDENTIALS=unverified");
    int deny_child = same(mode, "BOOT_CREDENTIALS=untrusted-child");
    int use_registered = use_credentials || same(mode, "BOOT_REGISTERED=1");
    static word attr[32] = {0x400}, desc[18]; // POSIX_SPAWN_SETSID
    static struct posix_credentials cred = {0xf0000, child_uid, child_gid, 2,
                                     {child_gid, advisory_group}, ~0u - 100u, "boot-audit"};
    prepare_credentials(desc, attr, &cred, sizeof attr);
    char *argv[] = {"boot-ipc-child", use_credentials ? "credentials" : use_registered ? "registered" :
                                    use_bootstrap_exec ? "bootstrap-exec" : 0, 0};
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
        *shared = expected;
        unsigned child = 0, status;
        if (use_credentials && expected == 3) {
            attr[29] = 0;
            prepare_credentials(desc, attr, &cred, 248); // Published XNU layout.
        }
        unsigned secondary = 0;
        if (expected == 3 && use_registered && !use_credentials) {
            if (call(-16, task, 1, (word)&secondary, 0, 0, 0) ||
                call(-21, task, secondary, secondary, 20, 0, 0) || !set_bootstrap(task, reply, secondary) ||
                call(-18, task, secondary, 0, 0, 0, 0)) return 91;
            argv[1] = "registered-pair";
        }
        if (spawn_boot_child(&child, use_credentials ? desc : 0, argv) || child != expected) return 6;
        if (use_credentials && (call(24, 0, 0, 0, 0, 0, 0) || call(47, 0, 0, 0, 0, 0, 0))) return 32;
        unsigned request[32] = {0};
        if (call(-31, (word)request, audit_trailer | 0x102, 0, sizeof request, receive, 3000) ||
            request[2] == 0 || request[3] != receive || request[5] != 780 || request[6] != 1) return 7;
        if (!boot_audit(request, child, use_credentials ? child_uid : 0,
                        use_credentials ? child_gid : 0)) return 19;
        unsigned old_version = request[19];
        unsigned old_token[8];
        if (use_credentials) {
            for (unsigned i = 0; i < 8; ++i) old_token[i] = request[12 + i];
            if (!audited_status(child, old_token, 0)) return 60;
            unsigned state;
            if (memory_status(child, &state) != 24 || state != (8 | 0x20 | 0x80)) return 87;
            if (dirty_control(child, dirty_get, 0) != 5 || dirty_control(child, dirty_set, 0) != -45 ||
                dirty_control(child, dirty_get, 0) != 5) return 78;
            char identity[128], ordinary[128];
            if (call(170, child, 11, (word)identity, sizeof identity, (word)old_token, 0) ||
                call(169, child, 11, (word)ordinary, sizeof ordinary, 0, 0) ||
                !identity[8] || !same(identity + 8, ordinary + 8)) return 61;
        }
        unsigned response[] = {18, 28, request[2], 0, 0, 781, child + 80};
        if (call(-31, (word)response, 1, 28, 0, 0, 0) ||
            !call(-31, (word)response, 1, 28, 0, 0, 0)) return 8;
        if (use_credentials || use_bootstrap_exec) {
            if (call(-31, (word)request, audit_trailer | 0x102, 0, sizeof request, receive, 3000) ||
                request[2] == 0 || request[3] != receive || request[5] != 782 || request[6] != 1 ||
                !boot_audit(request, child, use_credentials ? child_uid : 0,
                            use_credentials ? child_gid : 0) || request[19] <= old_version) return 62;
            if (use_credentials && (!audited_status(child, old_token, -3) ||
                !audited_status(child, request + 12, 0))) return 63;
            if (use_credentials) {
                unsigned state;
                if (dirty_control(child, dirty_get, 0) != 1 || memory_status(child, &state) != 24 || state != 8)
                    return 79;
            }
            response[2] = request[2];
            if (call(-31, (word)response, 1, 28, 0, 0, 0)) return 64;
        }
        word alias = 0;
        if (!use_credentials && !use_bootstrap_exec) {
            unsigned target = secondary ? secondary : receive;
            if (call(-31, (word)request, audit_trailer | 0x102, 0, sizeof request, target, 3000) ||
                request[3] != target || request[5] != 784 || request[1] != 40 ||
                request[20] != child || request[22] != old_version) return 24;
            unsigned map[32] = {0x80001513,100,task,reply,0,4811,1,request[7],0,19u<<16,0,1,
                                0,0,16384,0,0,0,1,0,0,0,1,1,1};
            if (call(-31, (word)map, 3, 100, sizeof map, reply, 0) || map[1] != 44 || map[8]) return 25;
            alias = map[9] | ((word)map[10] << 32);
            unsigned ready[] = {18,24,request[2],0,0,783};
            if (*(volatile unsigned*)alias || call(-31, (word)ready, 1, 24, 0, 0, 0)) return 26;
        }
        if (call(7, child, (word)&status, 0, 0, 0, 0) != child ||
            status != (37 << 8) || call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 9;
        if (alias && *(volatile unsigned*)alias != child) return 27;
        if (secondary && (!set_bootstrap(task, reply, 0) || bootstrap(task, reply))) return 92;
        if (use_credentials && (!audited_status(child, request + 12, -3) ||
            dirty_control(child, dirty_get, 0) != -3)) return 65;
    }
    if (call(267, key, 0, 0, 0, 0, 0) || call(266, key, 0, 0, 0, 0, 0) != -2 || *shared != 3)
        return 32;
    if (use_registered) {
        if (!set_registered(task, reply, 0) || registered(task, reply) || bootstrap(task, reply) ||
            call(-42, task, receive, 42, 0, 0, 0)) return 16;
        return output(1, "registered IPC OK\n", 18) == 18 ? 0 : 17;
    }
    if (!set_bootstrap(task, reply, 0) || bootstrap(task, reply)) return 10;
    return output(1, "boot IPC OK\n", 12) == 12 ? 0 : 11;
}
