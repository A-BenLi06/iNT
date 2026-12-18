#include "calls.h"

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

enum { task_bootstrap = 4, host_launchctl = 16, local_node = -1, copy_send = 19, make_once = 21 };

static int set_special(unsigned dest, unsigned reply, unsigned slot, unsigned name) {
    unsigned id = slot == task_bootstrap ? 3410 : 413;
    unsigned m[32] = {0x80000000u | copy_send | (make_once << 8), 52, dest, reply, 0, id,
                      1, name, 0, copy_send << 16, 0, 1, slot};
    return !call(-31, (word)m, 3, 52, sizeof m, reply, 0) && m[5] == id + 100 && !m[8];
}

static unsigned get_special(unsigned dest, unsigned reply, unsigned slot) {
    unsigned id = slot == task_bootstrap ? 3409 : 412, size = slot == task_bootstrap ? 36 : 40;
    unsigned m[32] = {copy_send | (make_once << 8), size, dest, reply, 0, id, 0, 1,
                      slot == task_bootstrap ? task_bootstrap : local_node, slot};
    if (call(-31, (word)m, 3, size, sizeof m, reply, 0) || m[5] != id + 100 ||
        m[6] != 1 || m[9] != (17 << 16)) return ~0u;
    return m[7];
}

static int drop_send(unsigned task, unsigned name) {
    unsigned type;
    return !call(-18, task, name, 0, 0, 0, 0) &&
           !call(-76, task, name, (word)&type, 0, 0, 0) && type == (1 << 17);
}

static int special_ports(unsigned task, unsigned reply) {
    unsigned host = call(-29, 0, 0, 0, 0, 0, 0), name, previous, notification[32];
    unsigned inbox = call(-26, 0, 0, 0, 0, 0, 0);
    if (call(-16, task, 1, (word)&name, 0, 0, 0) ||
        call(-21, task, name, name, 20, 0, 0) ||
        call8(-77, task, name, 70, 1, inbox, make_once, (word)&previous, 0) || previous) return 14;
    if (!set_special(task, reply, task_bootstrap, name) ||
        get_special(host, reply, host_launchctl)) return 15;
    // Both slots hold independent copies. No extra user references after COPY_SEND.
    if (!set_special(host, reply, host_launchctl, name) || !drop_send(task, name)) return 16;
    if (get_special(task, reply, task_bootstrap) != name || !drop_send(task, name)) return 17;
    if (!set_special(task, reply, task_bootstrap, 0) || get_special(task, reply, task_bootstrap)) return 18;
    if (get_special(host, reply, host_launchctl) != name || !drop_send(task, name)) return 19;
    // MACH_NOTIFY_NO_SENDERS fires only after clearing the last kernel reference.
    if (call(-31, (word)notification, 0x102, 0, sizeof notification, inbox, 0) != 0x10004003) return 20;
    if (!set_special(host, reply, host_launchctl, 0) || get_special(host, reply, host_launchctl)) return 21;
    if (call(-31, (word)notification, 0x102, 0, sizeof notification, inbox, 0) ||
        notification[5] != 70 || notification[8] != 1) return 22;
    return 0;
}

static unsigned register_ports(unsigned task, unsigned reply, unsigned a, unsigned b, unsigned c) {
    unsigned m[32] = {0x80000000u | copy_send | (make_once << 8), 64, task, reply, 0, 3403,
                      3, a, 0, copy_send << 16, b, 0, copy_send << 16, c, 0, copy_send << 16};
    if (call(-31, (word)m, 3, 64, sizeof m, reply, 0) || m[5] != 3503) return ~0u;
    return m[8];
}

static int lookup_ports(unsigned task, unsigned reply, unsigned a, unsigned b, unsigned c) {
    unsigned m[32] = {copy_send | (make_once << 8), 24, task, reply, 0, 3404};
    return !call(-31, (word)m, 3, 24, sizeof m, reply, 0) && m[5] == 3504 && m[1] == 64 &&
           m[6] == 3 && m[7] == a && m[10] == b && m[13] == c &&
           m[9] == (17 << 16) && m[12] == (17 << 16) && m[15] == (17 << 16);
}

static int registered_ports(unsigned task, unsigned reply) {
    unsigned name;
    if (!lookup_ports(task, reply, 0, 0, 0) || call(-16, task, 1, (word)&name, 0, 0, 0) ||
        call(-21, task, name, name, 20, 0, 0)) return 23;
    if (register_ports(task, reply, name, 0, name) || !drop_send(task, name)) return 24;
    // A receive-only name in the last slot must leave the entire tuple intact.
    if (register_ports(task, reply, 0, 0, name) != 17 ||
        !lookup_ports(task, reply, name, 0, name)) return 25;
    // Duplicate slots each deliver a user reference.
    if (call(-18, task, name, 0, 0, 0, 0) || !drop_send(task, name)) return 26;
    if (register_ports(task, reply, 0, 0, 0) || !lookup_ports(task, reply, 0, 0, 0)) return 27;
    return 0;
}

static int session(long pid) {
    char login[16];
    if (call(50, (word)"root", 0, 0, 0, 0, 0) != (pid == 1 ? 0 : -1) ||
        call(49, (word)login, sizeof login, 0, 0, 0, 0) || !equal(login, pid == 1 ? "root" : "")) return 28;
    if (call(147, 0, 0, 0, 0, 0, 0) != pid || call(147, 0, 0, 0, 0, 0, 0) != -1 ||
        call(310, pid, 0, 0, 0, 0, 0) != pid || call(151, 0, 0, 0, 0, 0, 0) != pid ||
        call(81, 0, 0, 0, 0, 0, 0) != pid || call(310, pid + 1, 0, 0, 0, 0, 0) != -3) return 29;
    if (call(446, -1, 1, 0, 0, 0, 0) || call(446, pid, ~0u, 0, 0, 0, 0) != -45) return 30;
    return 0;
}

static int boot_files(long executable) {
    unsigned char volume[2168];
    if (call(347, 0, 0, 2, 0, 0, 0) != 1 ||
        call(347, (word)volume, sizeof volume - 1, 2, 0, 0, 0) ||
        call(347, (word)volume, sizeof volume, 2, 0, 0, 0) != 1 ||
        !equal((char *)volume + 88, "/") || call(347, 1, sizeof volume, 2, 0, 0, 0) != -14) return 64;
    long root = call(5, (word)"/", 0, 0, 0, 0, 0);
    word flags = ~0UL;
    if (root < 0 || call(242, (word)"/", 0x40084a6a, (word)&flags, 0, 0, 0) || flags ||
        call(245, root, ~0u, (word)&flags, 0, 0, 0) != -45) return 31;
    if (call(12, (word)"/sbin", 0, 0, 0, 0, 0) || call(13, executable, 0, 0, 0, 0, 0) != -20 ||
        call(5, (word)"launchd", 0, 0, 0, 0, 0) < 0 || call(13, root, 0, 0, 0, 0, 0) ||
        call(5, (word)"launchd", 0, 0, 0, 0, 0) != -2) return 32;
    long console = call(5, (word)"/dev/console", 1, 0, 0, 0, 0);
    if (console < 0 || call(90, console, console, 0, 0, 0, 0) != console ||
        call(90, console, -1, 0, 0, 0, 0) != -9 || call(90, console, root, 0, 0, 0, 0) != root ||
        call(6, console, 0, 0, 0, 0, 0) || output(root, "console", 7) != 7) return 33;
    return 0;
}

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

static long proc_poll(struct proc_event *change, struct proc_event *result) {
    enum { kevent_id = 375, workloop = 0x400, immediate = 1 };
    return call8(kevent_id, (word)result, (word)change, change != 0, (word)result, 1, 0, 0, workloop | immediate);
}

static void unexpected_worker(void) {
    call(1, 54, 0, 0, 0, 0, 0);
    __builtin_trap();
}

static int spawn_probe(void) {
    int child = -1, status = -1;
    char name[] = "worker alias", setting[] = "PROBE=guest value";
    char *args[] = {name, 0}, *env[] = {setting, 0};
    word path = (word)"/sbin/probe";
    if (call(244, (word)&child, (word)"/sbin/missing", 0, (word)args, (word)env, 0) != -2) return 34;
    if (call(244, (word)&child, 1, 0, (word)args, (word)env, 0) != -14 ||
        call(244, (word)&child, path, 0, 1, (word)env, 0) != -14 ||
        call(244, (word)&child, path, 0, (word)args, 1, 0) != -14) return 35;
    if (call(244, (word)&child, path, 0, (word)args, (word)env, 0) || child <= 1) return 36;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child || status != (37 << 8)) return 38;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != -10) return 39;

    // Darwin's spawn descriptor starts with the attribute size and user pointer.
    enum { start_suspended = 0x80, nohang = 1, sigcont = 19 };
    word attributes[32] = {start_suspended}, descriptor[16] = {sizeof attributes, 1};
    if (call(244, (word)&child, path, (word)descriptor, (word)args, (word)env, 0) != -14) return 41;
    descriptor[1] = (word)attributes;
    child = status = -1;
    if (call(244, (word)&child, path, (word)descriptor, (word)args, (word)env, 0) || child <= 1) return 42;
    if (call(7, child, (word)&status, nohang, 0, 0, 0) || status != -1) return 43;
    word registration[7] = {56, 0, 0, 64, 16};
    if (call(366, (word)unexpected_worker, (word)unexpected_worker, 16384,
             (word)registration, sizeof registration, 0) < 0) return 53;
    enum { proc = -5, add = 1, enable = 4, disable = 8, oneshot = 16, clear = 32, eof = 0x8000 };
    const unsigned note_exit = 0x80000000, note_status = 0x04000000;
    struct proc_event watch = {(word)child, proc, add, 0, 123, note_exit | note_status, 0, -1, {0}};
    struct proc_event event;
    if (proc_poll(&watch, &event)) return 47;
    watch.flags = disable;
    if (proc_poll(&watch, &event)) return 48;
    if (call(37, child, sigcont, 0, 0, 0, 0)) return 44;
    if (call(7, child, (word)&status, 0, 0, 0, 0) != child || status != (37 << 8)) return 45;
    if (call(7, child, (word)&status, nohang, 0, 0, 0) != -10) return 46;
    // Reaping does not consume an exit already queued for a disabled note.
    if (proc_poll(0, &event)) return 49;
    watch.flags = enable;
    if (proc_poll(&watch, &event) != 1 || event.ident != (word)child || event.filter != proc ||
        event.flags != (eof | oneshot | clear) || event.udata != watch.udata ||
        event.fflags != (note_exit | note_status) || event.data != status) return 50;
    if (proc_poll(0, &event)) return 51;
    watch.flags = add;
    if (proc_poll(&watch, &event) != 1 || !(event.flags & 0x4000) || event.data != 3) return 52;
    return 0;
}

int main(int argc, char **argv, char **envp, char **apple) {
    if (argc != 1 || !argv[0] || argv[1]) return 1;
    long pid = call(20, 0, 0, 0, 0, 0, 0);
    int init = pid == 1, probe = equal(argv[0], "worker alias");
    if (pid < 1 || call(39, 0, 0, 0, 0, 0, 0) != !init) return 2;
    unsigned uid = init || probe ? 0 : 501;
    if (call(24, 0, 0, 0, 0, 0, 0) != uid || call(25, 0, 0, 0, 0, 0, 0) != uid ||
        call(47, 0, 0, 0, 0, 0, 0) != uid || call(43, 0, 0, 0, 0, 0, 0) != uid) return 3;

    // task_info(TASK_AUDIT_TOKEN) must report the same credentials as BSD.
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned audit[32] = {19 | (21 << 8), 40, task, reply, 0, 3405, 0, 1, 15, 8};
    if (call(-31, (word)audit, 3, 40, sizeof audit, reply, 0) ||
        audit[5] != 3505 || audit[8] || audit[9] != 8 || audit[15] != pid) return 4;
    for (int i = 11; i <= 14; ++i)
        if (audit[i] != uid) return 5;
    if (init || probe) {
        // Both test images are unsigned. CS_OPS_STATUS must overwrite all flags.
        unsigned flags = ~0u;
        if (call(169, pid, 0, (word)&flags, sizeof flags, 0, 0) || flags) return 60;
        if (call(169, pid + 1, 0, (word)&flags, sizeof flags, 0, 0) != -3) return 61;
        if (call(169, pid, 0, 1, sizeof flags, 0, 0) != -14) return 62;
        if (call(169, pid, 0, (word)&flags, sizeof flags - 1, 0, 0) != -22) return 63;
    }
    if (probe) {
        // POSIX permits argv[0] to differ from the actual executable path.
        if (init || !envp[0] || !equal(envp[0], "PROBE=guest value") || envp[1] ||
            !equal(*apple, "executable_path=/sbin/probe")) return 40;
        return 37;
    }
    // Only an ordinary app inherits the host's bootstrap service.
    unsigned bootstrap = get_special(task, reply, task_bootstrap);
    if (bootstrap == ~0u || (bootstrap == 0) != init) return 6;
    int error = session(pid);
    if (error) return error;
    if (init && (error = special_ports(task, reply))) return error;
    if (init && (error = registered_ports(task, reply))) return error;

    char path[1024];
    if (call(336, 2, pid, 11, 0, (word)path, sizeof path) || !equal(path, argv[0])) return 7;
    if (!equal(*apple, init ? "executable_path=/sbin/launchd" : "executable_path=/App/launchd")) return 8;
    if (!equal(path, *apple + sizeof("executable_path=") - 1)) return 9;
    long fd = call(5, (word)path, 0, 0, 0, 0, 0);
    if (fd < 3 || call(92, fd, 50, (word)path, 0, 0, 0) || !equal(path, argv[0])) return 10;
    if (call(5, (word)path, 1, 0, 0, 0, 0) != -30) return 11;
    if (init && call(5, (word)"/App", 0, 0, 0, 0, 0) != -2) return 12;
    if (init && (error = boot_files(fd))) return error;
    if (init && (error = spawn_probe())) return error;
    return output(1, &pid, sizeof pid) == sizeof pid ? 0 : 13;
}
