#include "calls.h"

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static long spawn(unsigned *pid, const char *path, const void *actions, char *const *args, char *const *env) {
    return call(244, (word)pid, (word)path, (word)actions, (word)args, (word)env, 0);
}

// The event registration and disable/reap/enable sequence follows the
// userspace branch's boot probe at 368c6cf.
struct proc_event {
    word ident;
    short filter;
    unsigned short flags;
    unsigned qos;
    word udata;
    unsigned fflags, xflags;
    long data;
    word ext[4];
};
_Static_assert(sizeof(struct proc_event) == 72, "kevent_qos_s");

static long poll_exit(struct proc_event *change, struct proc_event *event) {
    return call8(375, (word)event, (word)change, change != 0, (word)event, 1, 0, 0, 0x401);
}

static void unexpected_worker(void) {
    call(1, 54, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static long register_worker(void) {
    word registration[7] = {56, 0, 0, 64, 16};
    return call(366, (word)unexpected_worker, (word)unexpected_worker, 16384,
                (word)registration, sizeof registration, 0);
}

struct file_action {
    int kind, fd;
    union {
        int to;
        struct { unsigned flags; unsigned short mode; char path[1024]; } open;
    } data;
};
_Static_assert(sizeof(struct file_action) == 1040, "XNU action stride");

static int suspended_child(char *const *args) {
    enum { open_device = 0, close_fd = 1, dup_fd = 2, inherit_fd = 3 };
    static struct {
        int capacity, count;
        struct file_action entries[4];
    } actions = {4, 4, {
        {inherit_fd, 1, {0}},
        {open_device, 4, {.open = {1, 0, "/dev/null"}}},
        {dup_fd, 4, {.to = 5}},
        {close_fd, 4, {0}},
    }};
    unsigned attrs[64] = {0x4488, 0, (1u << 1) | (1u << 8) | (1u << 16), 0};
    attrs[14] = 1;
    for (unsigned i = 17; i < 20; ++i) attrs[i] = ~0u;
    for (unsigned i = 28; i < 32; ++i) attrs[i] = ~0u;
    word desc[18] = {sizeof attrs, (word)attrs, sizeof actions, (word)&actions};
    char *env[] = {"BASIC_SPAWN=suspended", 0};
    unsigned pid = 0, status = 0xabcd;
    const char *path = "/sbin/spawn-child";
    // Each field independently requests policy the subsystem cannot enforce.
    const unsigned unsupportedOffsets[] = {9, 37, 42, 43, 49, 50};
    for (unsigned i = 0; i < sizeof unsupportedOffsets / sizeof *unsupportedOffsets; ++i) {
        unsigned index = unsupportedOffsets[i];
        attrs[index] = 1;
        if (spawn(&pid, path, desc, args, env) != -45 || pid) return 25 + i;
        attrs[index] = 0;
    }
    attrs[37] = 2; // A plain PID 1 has no signed panic-on-exit entitlement.
    if (spawn(&pid, path, desc, args, env) != -45 || pid) return 31;
    attrs[37] = 0;
    // LibSystem does not initialize the alignment bytes after one-byte fields.
    ((unsigned char *)attrs)[0xa9] = 0x5a;
    ((unsigned char *)attrs)[0xb2] = 0x5a;
    actions.entries[1].data.open.path[1] = 'C';
    if (spawn(&pid, path, desc, args, env) != -45 || pid) return 8;
    actions.entries[1].data.open.path[1] = 'd';
    actions.count--;
    if (spawn(&pid, path, desc, args, env) != -22 || pid) return 9;
    actions.count++;
    if (spawn(&pid, path, desc, args, env) || pid != 3) return 10;
    if (call(7, pid, (word)&status, 1, 0, 0, 0) || status != 0xabcd) return 11;
    struct { unsigned pid; int priority; word user_data; int limit; unsigned state; } memory;
    if (call(440, 1, pid, 0, 0, 0, 0) != sizeof memory ||
        call(440, 1, pid, 0, (word)&memory, sizeof memory, 0) != sizeof memory ||
        memory.pid != pid || memory.priority != 180 || memory.user_data || memory.limit != -1 ||
        memory.state != (0x80 | 1) || call(440, 1, pid, 0, (word)&memory, sizeof memory - 1, 0) != -22 ||
        call(440, 1, pid, 0, 1, sizeof memory, 0) != -14 ||
        call(440, 1, 1, 0, (word)&memory, sizeof memory, 0) != sizeof memory ||
        memory.pid != 1 || memory.priority != 999 || memory.state != 0x80) return 144;
    if (call(37, pid, 0, 0, 0, 0, 0)) return 12;
    unsigned flags = ~0u;
    if (call(169, pid, 0, (word)&flags, sizeof flags, 0, 0) || flags ||
        call(169, pid, 0, 1, sizeof flags, 0, 0) != -14 ||
        call(169, pid, 0, (word)&flags, sizeof flags - 1, 0, 0) != -22) return 23;
    // This unsigned caller must not get a trusted audit-token lookup.
    unsigned token[8] = {~0u, 0, 0, 0, 0, pid, 0, pid};
    flags = ~0u;
    if (call(170, pid, 0, (word)&flags, sizeof flags, (word)token, 0) != -1 || flags != ~0u) return 25;

    if (register_worker() < 0) return 13;
    enum { add = 1, enable = 4, disable = 8, oneshot = 16, clear = 32, eof = 0x8000 };
    const unsigned exit_status = 0x84000000;
    struct proc_event watch = {pid, -5, add | disable, 0, 123, exit_status, 0, -1, {0}};
    struct proc_event event;
    if (poll_exit(&watch, &event)) return 14;
    // The same child also has launchd's EV_DISPATCH2 subscription. Its
    // eventual exit must not be reported as a fork or an exec.
    enum { dispatch2 = 0x180 };
    struct proc_event combined = {pid, -5, add | enable | clear | dispatch2, 0x800008ff, 456,
                                  0xe0000000, 0, 0, {0}};
    struct proc_event observed;
    if (poll_exit(&combined, &observed)) return 89;
    if (call(37, pid, 19, 0, 0, 0, 0)) return 15;
    if (call(7, pid, (word)&status, 0, 0, 0, 0) != pid || status != (37 << 8)) return 16;
    if (poll_exit(0, &observed) != 1 || observed.ident != pid || observed.filter != -5 ||
        observed.flags != (dispatch2 | eof | oneshot | clear) || observed.fflags != 0x80000000 ||
        observed.data || observed.udata != 456 || poll_exit(0, &observed)) return 90;
    if (poll_exit(0, &event)) return 17;
    watch.flags = enable;
    if (poll_exit(&watch, &event) != 1 || event.ident != pid || event.filter != -5 ||
        event.flags != (eof | oneshot | clear) || event.fflags != exit_status ||
        event.data != status || event.udata != 123) return 18;
    if (poll_exit(0, &event) || call(37, pid, 19, 0, 0, 0, 0) != -3 ||
        call(440, 1, pid, 0, (word)&memory, sizeof memory, 0) != -3) return 19;
    return 0;
}

static int spawn_coalitions(long pid) {
    if (pid != 1) {
        word info[5] = {0};
        if (call(336, 2, pid, 20, 0, (word)info, sizeof info) != sizeof info) return 80;
        return output(1, info, 2 * sizeof(word)) == 2 * sizeof(word) ? 0 : 81;
    }
    struct membership {
        word id;
        unsigned role, reserved;
        word padding;
    } groups[2] = {{0}, {.role = 1}};
    _Static_assert(sizeof groups == 48, "Darwin spawn coalition block");
    enum { create = 1, terminate = 2, resource = 0, jetsam = 0x10 };
    if (call(458, create, (word)&groups[0].id, resource, 0, 0, 0) ||
        call(458, create, (word)&groups[1].id, jetsam, 0, 0, 0)) return 82;
    word ids[] = {groups[0].id, groups[1].id};
    if (!ids[0] || !ids[1] || ids[0] == ids[1] || output(1, ids, sizeof ids) != sizeof ids) return 83;

    word attrs[32] = {0};
    word desc[18] = {sizeof attrs, (word)attrs, [8] = sizeof groups, [9] = (word)groups};
    char *args[] = {"spawn-child", 0}, *env[] = {"SPAWN_COALITIONS=1", 0};
    const char *path = "/sbin/spawn-child";
    unsigned child = 0, status;
    // The embedded pointer and the descriptor must refer to the same block.
    attrs[0xd8 / sizeof(word)] = (word)&groups[1];
    if (spawn(&child, path, desc, args, env) != -22 || child) return 84;
    attrs[0xd8 / sizeof(word)] = desc[9];
    if (spawn(&child, path, desc, args, env) || child <= 1) return 85;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child || status) return 86;
    if (call(458, terminate, (word)&groups[1].id, 0, 0, 0, 0)) return 87;
    child = 0;
    if (spawn(&child, path, desc, args, env) != -3 || child) return 88;
    return 0;
}

static int registered_memory(long pid, const char *mode) {
    enum { page = 16384, masked_rw = 0x43, vm_share = 0x400000, rpc = 19 | (21 << 8) };
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), reply = call(-26, 0, 0, 0, 0, 0, 0);
    if (pid != 1) {
        unsigned lookup[32] = {rpc, 24, task, reply, 0, 3404};
        if (call(-31, (word)lookup, 3, 24, sizeof lookup, reply, 0) || lookup[5] != 3504 ||
            lookup[6] != 3 || lookup[9] != (17 << 16) || lookup[10] || lookup[13]) return 71;
        if (same(mode, "SPAWN_MEMORY=cleared")) return lookup[7] ? 76 : 0;
        if (!lookup[7]) return 71;
        // mach_vm_map with copy=false must refer to the parent's backing page.
        unsigned map[32] = {0x80000000u | rpc, 100, task, reply, 0, 4811, 1, lookup[7], 0, 19 << 16,
                            0, 1, 0, 0, page, 0, 0, 0, 1, 0, 0, 0, masked_rw, masked_rw, 2};
        if (call(-31, (word)map, 3, 100, sizeof map, reply, 0) || map[5] != 4911 || map[8]) return 72;
        word address = map[9] | ((word)map[10] << 32);
        volatile unsigned *data = (volatile unsigned *)address;
        if (!address || address % page || data[0] != 0x12345678) return 73;
        char *args[] = {"spawn-child", 0};
        char *env[] = {"SPAWN_MEMORY=exec", 0};
        if (same(mode, "SPAWN_MEMORY=exec")) {
            data[1] = 0x87654321;
            unsigned clear[32] = {0x80000000u | rpc, 64, task, reply, 0, 3403, 3,
                                  0, 0, 19 << 16, 0, 0, 19 << 16, 0, 0, 19 << 16};
            if (call(-31, (word)clear, 3, 64, sizeof clear, reply, 0) || clear[5] != 3503 || clear[8]) return 74;
            env[0] = "SPAWN_MEMORY=cleared";
        }
        call(59, (word)"/sbin/spawn-child", (word)args, (word)env, 0, 0, 0);
        return 75;
    }

    word source = 0;
    if (call(-10, task, (word)&source, page, 1, 0, 0) || !source || source % page) return 74;
    volatile unsigned *data = (volatile unsigned *)source;
    data[0] = 0x12345678;
    data[1] = 0;
    unsigned entry[32] = {0x80000000u | rpc, 68, task, reply, 0, 4817, 1, 0, 0, 19 << 16,
                          0, 1, page, 0, (unsigned)source, (unsigned)(source >> 32), vm_share | masked_rw};
    if (call(-31, (word)entry, 3, 68, sizeof entry, reply, 0) || entry[5] != 4917 ||
        entry[6] != 1 || !entry[7] || entry[12] != page) return 75;
    unsigned actions[8] = {2, 1, 4, 0, entry[7], 0, 0, 0};
    word attrs[32] = {0};
    attrs[0xc8 / sizeof(word)] = (word)actions;
    word desc[18] = {sizeof attrs, (word)attrs, 0, 0, sizeof actions, (word)actions};
    char *args[] = {"spawn-child", 0}, *env[] = {"SPAWN_MEMORY=1", 0};
    unsigned child, status;
    attrs[0xc8 / sizeof(word)] = 0;
    if (spawn(&child, "/sbin/spawn-child", desc, args, env) != -22) return 80;
    attrs[0xc8 / sizeof(word)] = (word)actions;
    actions[4] = task;
    if (spawn(&child, "/sbin/spawn-child", desc, args, env) != -45) return 81;
    actions[4] = entry[7];
    if (spawn(&child, "/sbin/spawn-child", desc, args, env)) return 76;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child) return 77;
    if (status) return status >> 8 ? status >> 8 : 78;
    if (data[1] != 0x87654321) return 79;
    return 0;
}

static int nested_child(char *role, unsigned expected_pid, unsigned expected_exit, char *budget) {
    char *args[] = {"spawn-child", role, 0};
    char *env[] = {budget, 0};
    unsigned child, status;
    if (spawn(&child, "/sbin/spawn-child", 0, args, env) || child != expected_pid) return 60;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child) return 61;
    if (status != (expected_exit << 8)) return status >> 8 ? status >> 8 : 62;
    if (call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 63;
    return 0;
}

static int boot_version(long pid) {
    const char product[] = "kern.osproductversion", release[] = "kern.osreleasetype";
    const char version[] = "27.77.3";
    char output[48];
    word length = sizeof output;
    if (pid == 1 && (call(274, (word)product, sizeof product - 1, (word)output, (word)&length, 0, 0) ||
        length != 1 || output[0] ||
        call(274, (word)product, sizeof product - 1, 0, 0, 1, sizeof version) != -14 ||
        call(274, (word)product, sizeof product - 1, 0, 0, (word)version, sizeof output) != -22 ||
        call(274, (word)product, sizeof product - 1, 0, 0, (word)version, sizeof version - 1))) return 140;
    unsigned lookup[] = {0, 3}, oid = 0;
    length = sizeof oid;
    if (call(202, (word)lookup, 2, (word)&oid, (word)&length, (word)product, sizeof product - 1) ||
        length != sizeof oid || !oid) return 141;
    length = sizeof output;
    if (call(202, (word)&oid, 1, (word)output, (word)&length, 0, 0) ||
        length != sizeof version || !same(output, version) ||
        call(202, (word)&oid, 1, 0, 0, (word)version, sizeof version) != -1) return 142;
    if (pid != 1 && call(274, (word)release, sizeof release - 1, 0, 0, (word)version, sizeof version) != -1)
        return 143;
    return 0;
}

static int spawn_tree(long pid, int argc, char **argv, char *budget, int limit) {
    long parent = call(39, 0, 0, 0, 0, 0, 0);
    if (call(24, 0, 0, 0, 0, 0, 0) || call(47, 0, 0, 0, 0, 0, 0)) return 64;
    int version_error = boot_version(pid);
    if (version_error) return version_error;
    if (argc == 1) {
        if (pid != 1 || parent) return 65;
        int error = nested_child("child", 2, 37, budget);
        if (limit == 2) return error;
        // PID 3 was allocated by the child, so init must advance past it.
        return error ? error : nested_child("sibling", 4, 39, budget);
    }
    if (argc != 2) return 66;
    if (same(argv[1], "child")) {
        if (pid != 2 || parent != 1) return 67;
        if (limit == 2) {
            char *args[] = {"spawn-child", "grandchild", 0};
            char *env[] = {budget, 0};
            unsigned child = 0;
            return spawn(&child, "/sbin/spawn-child", 0, args, env) == -35 && !child ? 37 : 71;
        }
        int error = nested_child("grandchild", 3, 38, budget);
        return error ? error : 37;
    }
    if (same(argv[1], "grandchild")) {
        if (pid != 3 || parent != 2) return 68;
        long fd = call(5, (word)"/var/spawn-tree", 0x601, 0600, 0, 0, 0);
        unsigned record[] = {pid, parent};
        if (fd < 0 || output(fd, record, sizeof record) != sizeof record ||
            call(6, fd, 0, 0, 0, 0, 0)) return 69;
        return 38;
    }
    if (!same(argv[1], "sibling") || pid != 4 || parent != 1) return 70;
    return 39;
}

struct proc_unique_info {
    unsigned char uuid[16];
    word unique, parent;
    int version, parent_version;
    word reserved[2];
};

struct proc_snapshot {
    struct proc_unique_info identity;
    word start_seconds, start_micros;
};
_Static_assert(sizeof(struct proc_unique_info) == 56, "Darwin process unique descriptor");

static int read_proc_snapshot(unsigned pid, const char *command, struct proc_snapshot *snapshot) {
    struct {
        unsigned fields[12];
        char comm[16], name[32];
        unsigned tail[6];
        word start_seconds, start_micros;
        struct proc_unique_info unique;
    } info;
    _Static_assert(sizeof(info) == 192, "Darwin BSD information with identity");
    struct {
        unsigned pid, parent, group, status;
        char comm[16];
        unsigned flags, credentials[6], reserved;
    } short_info;
    _Static_assert(sizeof(short_info) == 64, "Darwin short BSD information");
    if (call(336, 2, pid, 13, 1, (word)&short_info, sizeof short_info - 1) != -12 ||
        call(336, 2, pid, 13, 1, (word)&short_info, sizeof short_info) != sizeof short_info ||
        call(336, 2, pid, 18, 1, (word)&info, sizeof info) != sizeof info ||
        call(336, 2, pid, 17, 1, (word)&snapshot->identity, sizeof snapshot->identity) != sizeof snapshot->identity)
        return 0;
    if (short_info.pid != pid || short_info.parent != (pid == 1 ? 0 : 1) ||
        short_info.status != 2 || !(short_info.flags & 0x10) || !same(short_info.comm, command) ||
        info.fields[3] != pid || info.fields[4] != short_info.parent || info.fields[1] != short_info.status ||
        info.tail[1] != short_info.group || info.tail[3] != ~0u ||
        !same(info.comm, command) || !same(info.name, command) || !info.start_seconds || info.start_micros >= 1000000 ||
        info.unique.unique != snapshot->identity.unique || info.unique.parent != snapshot->identity.parent ||
        info.unique.version != snapshot->identity.version || !info.unique.unique)
        return 0;
    snapshot->start_seconds = info.start_seconds;
    snapshot->start_micros = info.start_micros;
    return 1;
}

static int exec_probe(long pid, int argc, char **argv, char **envp, char **apple) {
    enum { append = 0x8, cloexec = 0x1000000, clofork = 0x8000000 };
    const int spawn_exec = envp[1] && same(envp[1], "EXEC_IMPL=spawn");
    const char *record = "/var/exec-proc-identity";
    if (envp[1] && (!spawn_exec || envp[2])) return 34;
    if (pid == 1) {
        unsigned child, status;
        char *args[] = {"before", 0};
        char *env[] = {"EXEC_PROBE=before", envp[1], 0};
        struct proc_snapshot self, before;
        if (!read_proc_snapshot(1, "launchd", &self)) return 83;
        // The child's first open should reuse this descriptor after spawn.
        if (call(5, (word)"/dev/null", 1 | clofork, 0, 0, 0, 0) != 3 ||
            spawn(&child, "/sbin/spawn-child", 0, args, env) || child != 2) return 31;
        if (call(7, child, (word)&status, 0, 0, 0, 0) != child) return 32;
        if (status != (43 << 8)) return status >> 8 ? status >> 8 : 42;
        if (call(7, -1, (word)&status, 1, 0, 0, 0) != -10) return 33;
        long fd = call(5, (word)record, 0, 0, 0, 0, 0);
        if (fd < 0 || call(3, fd, (word)&before, sizeof before, 0, 0, 0) != sizeof before ||
            before.identity.parent != self.identity.unique || before.identity.parent_version != self.identity.version)
            return 84;
        return 0;
    }
    // Both execve and SETEXEC must retain the launch credentials.
    if (pid != 2 || call(39, 0, 0, 0, 0, 0, 0) != 1 ||
        call(24, 0, 0, 0, 0, 0, 0) || call(47, 0, 0, 0, 0, 0, 0)) return 34;
    if (same(envp[0], "EXEC_PROBE=before")) {
        char *args[] = {"custom argv0", "new argument", 0};
        char *env[] = {"EXEC_PROBE=after", envp[1], 0};
        if (argc != 1 || !same(argv[0], "before") ||
            !same(*apple, "executable_path=/sbin/spawn-child")) return 35;
        struct proc_snapshot before;
        if (!read_proc_snapshot(2, "spawn-child", &before)) return 85;
        long fd = call(5, (word)record, 0x601, 0600, 0, 0, 0);
        if (fd < 0 || output(fd, &before, sizeof before) != sizeof before || call(6, fd, 0, 0, 0, 0, 0))
            return 86;
        unsigned mask = 1u << 1;
        if (call(147, 0, 0, 0, 0, 0, 0) != pid || call(50, (word)"operator", 0, 0, 0, 0, 0) ||
            call(48, 3, (word)&mask, 0, 0, 0, 0)) return 44;
        if (call(5, (word)"/dev/null", 1 | append | clofork, 0, 0, 0, 0) != 3 ||
            call(5, (word)"/dev/null", 1 | cloexec, 0, 0, 0, 0) != 4) return 36;
        if (spawn_exec) {
            static unsigned attr[64] = {0x4040}; // SETEXEC | CLOEXEC_DEFAULT.
            static struct {
                int capacity, count;
                struct file_action entries[4];
            } actions = {4, 4, {{3, 0, {0}}, {3, 1, {0}}, {3, 2, {0}}, {3, 3, {0}}}};
            word desc[18] = {sizeof attr, (word)attr, sizeof actions, (word)&actions};
            if (call(5, (word)"/dev/null", 1, 0, 0, 0, 0) != 5) return 36;
            attr[0xa8 / sizeof(unsigned)] = 1; // Protected system service launch.
            if (spawn(0, "/sbin/replacement", desc, args, env) != -45) return 37;
            attr[0xa8 / sizeof(unsigned)] = 0;
            if (spawn((unsigned *)1, "/sbin/missing", desc, args, env) != -2 ||
                output(4, "before", 6) != 6 || output(5, "before", 6) != 6) return 37;
            spawn((unsigned *)1, "/sbin/replacement", desc, args, env);
            return 38;
        }
        // A failed replacement must leave even the close-on-exec descriptor open.
        if (call(59, (word)"/sbin/missing", (word)args, (word)env, 0, 0, 0) != -2 ||
            output(4, "before", 6) != 6) return 37;
        call(59, (word)"/sbin/replacement", (word)args, (word)env, 0, 0, 0);
        return 38;
    }
    if (!same(envp[0], "EXEC_PROBE=after") || argc != 2 || !same(argv[0], "custom argv0") ||
        !same(argv[1], "new argument") || !same(*apple, "executable_path=/sbin/replacement")) return 39;
    if (output(3, "after", 5) != 5 || output(4, "closed", 6) != -9 ||
        call(92, 3, 3, 0, 0, 0, 0) != (1 | append)) return 40;
    if (spawn_exec) {
        unsigned token[8];
        if (output(5, "closed", 6) != -9 || !task_audit_token(token) ||
            token[5] != pid || token[7] <= (unsigned)pid) return 40;
    }
    char login[32];
    unsigned mask = 0;
    if (call(81, 0, 0, 0, 0, 0, 0) != pid || call(310, 0, 0, 0, 0, 0, 0) != pid ||
        call(49, (word)login, sizeof login, 0, 0, 0, 0) || !same(login, "operator") ||
        call(48, 0, 0, (word)&mask, 0, 0, 0) || mask != (1u << 1)) return 45;
    struct proc_snapshot before, after;
    long fd = call(5, (word)record, 0, 0, 0, 0, 0);
    if (fd < 0 || call(3, fd, (word)&before, sizeof before, 0, 0, 0) != sizeof before ||
        !read_proc_snapshot(2, "replacement", &after) ||
        before.identity.unique != after.identity.unique || before.identity.parent != after.identity.parent ||
        before.identity.parent_version != after.identity.parent_version ||
        before.identity.version >= after.identity.version || before.start_seconds != after.start_seconds ||
        before.start_micros != after.start_micros) return 87;
    return output(1, "exec child\n", 11) == 11 ? 43 : 41;
}

static int query_identity(unsigned pid, const char *name, int trusted) {
    unsigned flags = ~0u;
    char output[128];
    unsigned expected = name ? (trusted ? 0x24000003 : 0x20000002) : 0;
    if (call(169, pid, 0, (word)&flags, sizeof flags, 0, 0) || flags != expected)
        return 0;
    long status = call(169, pid, 11, (word)output, sizeof output, 0, 0);
    return name ? !status && same(output + 8, name) : status == -2;
}

static unsigned identity_timer(void) {
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned m[32] = {19 | (21 << 8), 40, task, reply, 0, 3418, 0, 1};
    if (call(-31, (word)m, 3, 40, sizeof m, reply, 0) || m[5] != 3518 ||
        !(m[0] & 0x80000000u) || m[6] != 1) return 0;
    return m[7];
}

static int identity_marker(char stage, char owner, int record, unsigned timer) {
    char name[] = "/var/csops-0-c";
    name[sizeof name - 4] = stage;
    name[sizeof name - 2] = owner;
    if (record) {
        long fd = call(5, (word)name, 0xa01, 0600, 0, 0, 0); // create, exclusive, write
        return fd >= 0 && !call(6, fd, 0, 0, 0, 0, 0);
    }
    for (unsigned i = 0; i < 200; ++i) {
        long fd = call(5, (word)name, 0, 0, 0, 0, 0);
        if (fd >= 0) return !call(6, fd, 0, 0, 0, 0, 0);
        if (fd != -2 || call(-38, timer, 0, 5000000, 0, 0, 0) != 49) return 0;
    }
    return 0;
}

static const char *identity_name(unsigned stage) {
    return stage == 0 ? "identity-before" : stage == 1 ? "identity-after" : 0;
}

static int query_der_impl(unsigned pid, int expected, unsigned stage, const unsigned *token) {
    enum { der_entitlements = 16 };
    unsigned char blob[] = {
        0xfa, 0xde, 0x71, 0x72, 0, 0, 0, 23, 0x70, 0x0d, 2, 1, 1,
        0xb0, 8, 0x30, 6, 0x0c, 1, 'a', 1, 1, stage == 0 ? 0xff : 0
    };
    unsigned char data[sizeof blob + 1] = {0xa5};
    long syscall = token ? 170 : 169;
    if (expected || stage == 3) {
        return call(syscall, pid, der_entitlements, (word)data, sizeof data, (word)token, 0) == expected &&
            data[0] == 0xa5;
    }
    if (call(syscall, pid, der_entitlements, (word)data, 7, (word)token, 0) != -34 || data[0] != 0xa5 ||
        call(syscall, pid, der_entitlements, 1, sizeof blob, (word)token, 0) != -14 ||
        call(syscall, pid, der_entitlements, (word)data, 8, (word)token, 0) != -34 ||
        data[0] || data[1] || data[2] || data[3] || data[4] || data[5] || data[6] || data[7] != sizeof blob)
        return 0;
    data[sizeof blob] = 0xa5;
    if (call(syscall, pid, der_entitlements, (word)data, sizeof data, (word)token, 0) ||
        data[sizeof blob] != 0xa5)
        return 0;
    for (unsigned i = 0; i < sizeof blob; ++i)
        if (data[i] != blob[i]) return 0;
    return 1;
}

static int query_der(unsigned pid, int expected, unsigned stage) {
    return query_der_impl(pid, expected, stage, 0);
}

static int exec_identity_probe(long pid, int argc, char **argv, char **envp) {
    const int has_der = envp[1] && !same(envp[1], "DER_MODE=plain");
    const int trusted = has_der && !same(envp[1], "DER_MODE=untrusted");
    const int tampered = has_der && same(envp[1], "DER_MODE=tampered");
    unsigned timer = identity_timer();
    if (!timer) return 90;
    if (pid == 1) {
        if (has_der) {
            unsigned token[8];
            if (!query_der(0, 0, 3) || !query_der(999, -3, 3) ||
                !task_audit_token(token) || !query_der_impl(1, 0, 3, token) ||
                !query_der_impl(999, -3, 3, token) ||
                call(170, 1, 16, 0, 0, 0, 0) != -22 ||
                call(170, 1, 16, 0, 0, 1, 0) != -14 ||
                call(170, 1, 2, 0, 0, (word)token, 0) != -45) return 100;
            ++token[5];
            if (!query_der_impl(1, -3, 3, token)) return 100;
        }
        for (unsigned i = 0; i < 3; ++i) {
            char stage[] = {(char)('0' + i), 0};
            char *args[] = {"before", stage, 0};
            unsigned attrs[64] = {0x80}, child, status;
            word desc[18] = {sizeof attrs, (word)attrs};
            if (spawn(&child, "/sbin/identity-before", desc, args, envp) || child != i + 2 ||
                !query_identity(child, identity_name(0), trusted) ||
                (has_der && !query_der(child, trusted ? 0 : -22, 0))) return 91;
            if (trusted && i == 0) {
                // The first suspended child's audit generation is 2.
                unsigned token[8] = {~0u, 0, 0, 0, 0, child, 0, 2}, flags = 0;
                if (call(170, child, 0, (word)&flags, sizeof flags, (word)token, 0) ||
                    flags != 0x24000003 || call(170, child, 0, (word)&flags, sizeof flags, 1, 0) != -14)
                    return 102;
                token[7]++;
                if (call(170, child, 0, (word)&flags, sizeof flags, (word)token, 0) != -3) return 103;
                token[7]--;
                token[5]++;
                if (call(170, child, 0, (word)&flags, sizeof flags, (word)token, 0) != -3) return 104;
            }
            if (call(37, child, 19, 0, 0, 0, 0)) return 91;
            unsigned image = trusted && i == 2 ? 0 : i;
            int der_error = !trusted ? -22 : tampered && i == 1 ? -85 : 0;
            if (!identity_marker(stage[0], 'c', 0, timer) || !query_identity(child, identity_name(image), trusted) ||
                (has_der && !query_der(child, der_error, image))) return 92;
            unsigned info[16];
            if (call(336, 2, child, 13, 1, (word)info, sizeof info) != sizeof info ||
                info[0] != child || info[1] != 1 || !(info[8] & 16) ||
                !same((char*)(info + 4), image == 0 ? "identity-before" :
                      image == 1 ? "identity-after" : "identity-unsign")) return 105;
            if (!identity_marker(stage[0], 'p', 1, timer)) return 92;
            if (call(7, child, (word)&status, 0, 0, 0, 0) != child || status ||
                call(169, child, 0, (word)&status, sizeof status, 0, 0) != -3) return 93;
        }
        return 0;
    }
    if (argc != 2 || argv[1][0] < '0' || argv[1][0] > '2' || argv[1][1]) return 94;
    char stage = argv[1][0];
    if (pid != stage - '0' + 2 || call(39, 0, 0, 0, 0, 0, 0) != 1) return 95;
    if (same(argv[0], "before")) {
        if (stage == '0') {
            if (call(59, (word)"/sbin/missing", (word)argv, (word)envp, 0, 0, 0) != -2) return 96;
        } else if (trusted && stage == '2') {
            if (call(59, (word)"/sbin/identity-unsigned", (word)argv, (word)envp, 0, 0, 0) != -13) return 96;
        } else {
            char *args[] = {"after", argv[1], 0};
            const char *replacement = stage == '1' ? "/sbin/identity-after" : "/sbin/identity-unsigned";
            call(59, (word)replacement, (word)args, (word)envp, 0, 0, 0);
            return 97;
        }
    } else if (!same(argv[0], "after") || stage == '0') return 98;
    unsigned image = trusted && stage == '2' ? 0 : stage - '0';
    int der_error = !trusted ? -22 : tampered && stage == '1' ? -85 : 0;
    if (has_der) {
        unsigned token[8];
        if (!task_audit_token(token) || token[5] != pid ||
            !query_der_impl(0, trusted ? der_error : -1, image, token)) return 101;
        ++token[7];
        if (!query_der_impl(0, trusted ? -3 : -1, image, token)) return 101;
    }
    if (!query_identity(0, identity_name(image), trusted) ||
        (has_der && (!query_der(0, der_error, image) || !query_der(1, -3, 3))) ||
        !identity_marker(stage, 'c', 1, timer) ||
        !identity_marker(stage, 'p', 0, timer)) return 99;
    return 0;
}

struct exit_reason_info {
    unsigned name_space;
    word code, flags;
    unsigned size;
} __attribute__((packed));
struct exit_reason_query {
    struct exit_reason_info info;
    word address;
} __attribute__((packed));
_Static_assert(sizeof(struct exit_reason_info) == 24 && sizeof(struct exit_reason_query) == 32, "exit reason ABI");

static int check_abort_reason(unsigned child, int uses_signal) {
    struct exit_reason_info basic;
    unsigned char data[96] = {0};
    struct exit_reason_query query = {{0}, (word)data};
    if (call(336, 2, child, 25, 0, (word)&basic, sizeof basic - 1) != -12 ||
        call(336, 2, child, 25, 0, (word)&basic, sizeof basic) != sizeof basic) return 0;
    if (basic.name_space != (uses_signal ? 2u : 1u) || basic.code != (uses_signal ? 15 : 42) ||
        basic.flags != (uses_signal ? 0x205 : 0x206)) return 0;
    if (call(336, 2, child, 24, 0, (word)&query, sizeof query) != -12) return 0;
    query.info.size = sizeof data;
    if (call(336, 2, child, 24, 0, (word)&query, sizeof query) != sizeof query ||
        query.info.name_space != basic.name_space || query.info.code != basic.code ||
        query.info.flags != basic.flags || query.info.size != basic.size) return 0;
    struct item { unsigned type, size; word flags; } __attribute__((packed));
    struct item *header = (void *)data, *description = (void *)(data + 16);
    if (header->type != 0x53a20900 || header->size || description->type != 0x1002 ||
        description->size != 16 || !same((char *)data + 32, uses_signal ? "signal reason" : "spawn probe"))
        return 0;
    if (!uses_signal) {
        struct item *payload = (void *)(data + 48);
        if (basic.size != 96 || payload->type != 0x1003 || payload->size != 16 || payload->flags != 0x8c ||
            data[64] != 0x11 || data[65] != 0 || data[66] != 0x33 || data[67] != 0x44) return 0;
    }
    if (uses_signal && basic.size != 64) return 0;
    struct item *end = (void *)(data + basic.size - 16);
    return end->type == 0xf19158ed && !end->size;
}

static int critical_child(char *mode, unsigned expected, unsigned policy) {
    unsigned char blob[128] = {0};
    if (call(169, 0, 16, (word)blob, 8, 0, 0) != -34 || blob[0] || blob[7] < 9 ||
        blob[7] > sizeof blob) return 81;
    unsigned size = blob[7];
    if (call(169, 0, 16, (word)blob, size, 0, 0) ||
        blob[0] != 0xfa || blob[1] != 0xde || blob[2] != 0x71 || blob[3] != 0x72 ||
        blob[7] != size || blob[8] != 0x70) return 82;
    unsigned attrs[64] = {0}, child = 0, status = ~0u;
    attrs[37] = policy;
    word desc[18] = {sizeof attrs, (word)attrs};
    const char *path = "/sbin/spawn-child";
    char *args[] = {"spawn-child", mode, 0};
    long result = spawn(&child, path, desc, args, 0);
    if (result == -45 && !child) return 0; // Verified separately by the host test.
    if (result || child != 2) return 32;
    struct exit_reason_info basic;
    if (call(336, 2, 1, 25, 0, (word)&basic, sizeof basic) != -13) return 58;
    if ((policy & 2 && same(mode, "critical-nonzero")) || (policy & 1 && same(mode, "critical-trap"))) {
        call(111, 0, 0, 0, 0, 0, 0); // Wait without reaping in the parent.
        return 33;
    }
    if (expected && register_worker() < 0) return 35;
    enum { add = 1, enable = 4, disable = 8 };
    struct proc_event watch = {child, -5, add | disable, 0, 0, 0x84000000, 0, 0, {0}};
    struct proc_event event;
    const int abort_reason = same(mode, "critical-abort") || same(mode, "critical-signal-term");
    if (abort_reason) {
        watch.flags = add | enable;
        word deadline = call(-3, 0, 0, 0, 0, 0, 0) + 2000000000ul;
        long found = poll_exit(&watch, &event);
        while (!found && (word)call(-3, 0, 0, 0, 0, 0, 0) < deadline)
            found = poll_exit(0, &event);
        if (found != 1 || event.ident != child || event.data != expected ||
            !check_abort_reason(child, same(mode, "critical-signal-term"))) return 56;
    } else if (expected && poll_exit(&watch, &event)) return 35;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child || status != expected) return 34;
    watch.flags = enable;
    if (expected && !abort_reason && (poll_exit(&watch, &event) != 1 || event.ident != child || event.data != expected))
        return 36;
    if (call(336, 2, child, 25, 0, (word)&basic, sizeof basic) != -3) return 57;
    output(1, "reaped child\n", 13);
    return 0;
}

static int app_volume_types(void) {
    struct {
        unsigned short count, reserved;
        unsigned common, volume, directory, file, fork;
    } attr = {5, 0, 4, 0, 0, 0, 0}; // ATTR_CMN_FSID
    const char *paths[] = {"/", "/App", "/Data"};
    for (unsigned n = 0; n < sizeof paths / sizeof *paths; ++n) {
        unsigned fs[2168 / 4], identity[3];
        long status = call(345, (word)paths[n], (word)fs, 0, 0, 0, 0); // statfs64
        if (n == 0 && status == -13) continue; // This application has no system directory.
        if (status || fs[13] != 1 || fs[15] != 1 ||
            call(220, (word)paths[n], (word)&attr, (word)identity, sizeof identity, 0, 0) ||
            identity[0] != sizeof identity || identity[1] != fs[12] || identity[2] != fs[13]) return 52;
    }
    return 0;
}

static int app_helper(void) {
    if (call(24, 0, 0, 0, 0, 0, 0) != 501 || call(47, 0, 0, 0, 0, 0, 0) != 501 ||
        call(39, 0, 0, 0, 0, 0, 0) <= 1) return 41;
    long fd = call(5, (word)"/Data/tmp/spawn-owner", 0, 0, 0, 0, 0);
    unsigned parent = 0;
    if (fd < 0 || call(3, fd, (word)&parent, sizeof parent, 0, 0, 0) != sizeof parent ||
        call(39, 0, 0, 0, 0, 0, 0) != parent) return 42;
    if (call(97, 2, 1, 0, 0, 0, 0) != -78) return 51; // Parent launched with network off.
    int volumes = app_volume_types();
    if (volumes) return volumes;
    call(6, fd, 0, 0, 0, 0, 0);
    fd = call(5, (word)"/Data/tmp/spawn-reply", 0x601, 0600, 0, 0, 0);
    if (fd < 0 || output(fd, "b", 1) != 1 || call(6, fd, 0, 0, 0, 0, 0)) return 43;
    return 37;
}

static int app_parent(int expect_tamper, const char *otherApp) {
    const char *helper = "/App/Helpers/app-child";
    char *args[] = {"app-child", "--app-child", 0};
    unsigned child = 0, status = 0;
    if (expect_tamper) return spawn(&child, helper, 0, args, 0) == -13 && !child ? 0 : 44;
    const char *denied[] = {"/usr/libexec/trustd", "/Data/tmp/app-child", "/App/../another-app",
                            "/App/PlugIns/Other.appex/other", "/App/after-install", otherApp};
    for (unsigned i = 0; i < sizeof denied / sizeof *denied; ++i)
        if (spawn(&child, denied[i], 0, args, 0) != -13 || child) return 45;
    char *env[] = {"DYLD_INSERT_LIBRARIES=/Data/tmp/extra.dylib", 0};
    if (spawn(&child, helper, 0, args, env) != -13 || child) return 46;

    unsigned parent = call(20, 0, 0, 0, 0, 0, 0);
    long fd = call(5, (word)"/Data/tmp/spawn-owner", 0x601, 0600, 0, 0, 0);
    if (fd < 0 || output(fd, &parent, sizeof parent) != sizeof parent || call(6, fd, 0, 0, 0, 0, 0)) return 47;
    if (spawn(&child, helper, 0, args, 0) || child <= 1 || child == parent) return 48;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child || status != (37 << 8)) return 49;
    if (call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 50;
    return 0;
}

int main(int argc, char **argv, char **envp, char **apple) {
    if (argc == 2 && same(argv[1], "--app-child")) return app_helper();
    if (argc == 3 && same(argv[1], "--app-parent")) return app_parent(0, argv[2]);
    if (argc == 3 && same(argv[1], "--app-tamper")) return app_parent(1, argv[2]);
    const long pid = call(20, 0, 0, 0, 0, 0, 0);
    if (pid == 1) {
        unsigned policy = 2;
        for (char **entry = envp; *entry; ++entry) {
            if (same(*entry, "SPAWN_POLICY=1")) policy = 1;
            if (same(*entry, "SPAWN_POLICY=3")) policy = 3;
            if (same(*entry, "SPAWN_POLICY=4")) policy = 4;
        }
        for (char **entry = envp; *entry; ++entry) {
            if (same(*entry, "SPAWN_CRITICAL=zero")) return critical_child("critical-zero", 0, policy);
            if (same(*entry, "SPAWN_CRITICAL=nonzero")) return critical_child("critical-nonzero", 37 << 8, policy);
            if (same(*entry, "SPAWN_CRITICAL=trap")) return critical_child("critical-trap", 5, policy);
            if (same(*entry, "SPAWN_CRITICAL=abort")) return critical_child("critical-abort", 6, policy);
            if (same(*entry, "SPAWN_CRITICAL=signal-term")) return critical_child("critical-signal-term", 6, policy);
            if (same(*entry, "SPAWN_CRITICAL=error")) return critical_child("critical-error", 9, policy);
        }
    } else if (argc == 2) {
        if (same(argv[1], "critical-zero")) return 0;
        if (same(argv[1], "critical-nonzero")) return 37;
        if (same(argv[1], "critical-trap")) __builtin_trap();
        if (same(argv[1], "critical-abort")) {
            const unsigned char payload[] = {0x11, 0, 0x33, 0x44};
            return call(521, 1, 42, (word)payload, sizeof payload, (word)"spawn probe", 0);
        }
        if (same(argv[1], "critical-signal-term")) return call(521, 2, 15, 0, 0, (word)"signal reason", 1);
        if (same(argv[1], "critical-error")) {
            __asm__ volatile("svc #0");
            return 0;
        }
    }
    if (envp[0] && same(envp[0], "EXEC_IDENTITY=1")) return exec_identity_probe(pid, argc, argv, envp);
    unsigned flags = ~0u;
    if (call(169, 0, 0, (word)&flags, sizeof flags, 0, 0) || flags) return 24;
    int io_policy[] = {0, 9, 1};
    if (call(322, 2, (word)io_policy, 0, 0, 0, 0) != -1 ||
        call(322, 1, (word)io_policy, 0, 0, 0, 0) || io_policy[2] ||
        call(322, 1, 1, 0, 0, 0, 0) != -14) return 28;
    int mib[] = {1, 6}, maxproc = 0;
    word bytes = sizeof maxproc;
    word denied = 99;
    word check[] = {(word)&denied, pid, (word)"mach-lookup", 6, (word)"test.service"};
    if (call(381, (word)"Sandbox", 2, (word)check, 0, 0, 0) || denied != 1) return 101;
    check[1] = pid + 1;
    if (call(381, (word)"Sandbox", 2, (word)check, 0, 0, 0) != -1) return 102;
    int treeLimit = 0;
    if (envp[0] && same(envp[0], "SPAWN_TREE=1")) treeLimit = 9;
    if (envp[0] && same(envp[0], "SPAWN_TREE=2")) treeLimit = 2;
    if (envp[0] && same(envp[0], "SPAWN_TREE=3")) treeLimit = 3;
    if (envp[0] && same(envp[0], "SPAWN_TREE=12")) treeLimit = 12;
    if (call(202, (word)mib, 2, (word)&maxproc, (word)&bytes, 0, 0) ||
        maxproc != (treeLimit ? treeLimit : 9)) return 22;
    if (envp[0] && same(envp[0], "SPAWN_COALITIONS=1")) return spawn_coalitions(pid);
    if (envp[0] && (same(envp[0], "SPAWN_MEMORY=1") || same(envp[0], "SPAWN_MEMORY=exec") ||
                   same(envp[0], "SPAWN_MEMORY=cleared"))) return registered_memory(pid, envp[0]);
    if (treeLimit) return spawn_tree(pid, argc, argv, envp[0], treeLimit);
    if (envp[0] && (same(envp[0], "EXEC_PROBE=parent") || same(envp[0], "EXEC_PROBE=before") ||
                    same(envp[0], "EXEC_PROBE=after"))) return exec_probe(pid, argc, argv, envp, apple);
    if (pid != 1) {
        if (call(39, 0, 0, 0, 0, 0, 0) != 1 || argc != 2 ||
            !same(argv[0], "custom-argv0") || !same(argv[1], "characters \" \\") ||
            !same(*apple, "executable_path=/sbin/spawn-child")) return 1;
        if (same(envp[0], "BASIC_SPAWN=suspended")) {
            unsigned sigmask = 0;
            if (pid != 3 || call(81, 0, 0, 0, 0, 0, 0) != pid || call(310, 0, 0, 0, 0, 0, 0) != pid ||
                call(48, 0, 0, (word)&sigmask, 0, 0, 0) || sigmask != (1u << 1) ||
                output(2, "error", 5) != -9 || output(4, "closed", 6) != -9 || output(5, "device", 6) != 6)
                return 20;
        } else if (!same(envp[0], "BASIC_SPAWN=guest only") || pid != 2) {
            return 21;
        }
        if (call(5, (word)"/sbin/spawn-child", 1, 0, 0, 0, 0) != -30) return 2;
        output(1, "spawn child\n", 12);
        return 37;
    }

    unsigned child = 0x12345678, status = 0;
    unsigned long long actions[18] = {8, 1};
    char *args[] = {"custom-argv0", "characters \" \\", 0};
    char *env[] = {"BASIC_SPAWN=guest only", 0};
    if (spawn(&child, "/sbin/../sbin/spawn-child", 0, args, env) != -13 ||
        spawn(&child, "/sbin/missing", 0, args, env) != -2 ||
        spawn(&child, "/sbin/invalid-child", 0, args, env) != -8 ||
        spawn(&child, "/sbin/spawn-child", actions, args, env) != -45 ||
        spawn((unsigned*)1, "/sbin/spawn-child", 0, args, env) != -14 ||
        child != 0x12345678) return 3;
    if (spawn(&child, "/sbin/spawn-child", 0, args, env) || child != 2) return 4;
    if (call(7, child, 1, 0, 0, 0, 0) != -14) return 5;
    if (call(400, child, (word)&status, 0, 0, 0, 0) != child || status != (37 << 8)) return 6;
    if (call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 7;
    return suspended_child(args);
}
