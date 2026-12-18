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

int main(int argc, char **argv, char **envp, char **apple) {
    (void)envp;
    if (argc != 1 || !argv[0] || argv[1]) return 1;
    long pid = call(20, 0, 0, 0, 0, 0, 0);
    int init = pid == 1;
    if (pid < 1 || call(39, 0, 0, 0, 0, 0, 0) != !init) return 2;
    unsigned uid = init ? 0 : 501;
    if (call(24, 0, 0, 0, 0, 0, 0) != uid || call(25, 0, 0, 0, 0, 0, 0) != uid ||
        call(47, 0, 0, 0, 0, 0, 0) != uid || call(43, 0, 0, 0, 0, 0, 0) != uid) return 3;

    // task_info(TASK_AUDIT_TOKEN) must report the same credentials as BSD.
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned audit[32] = {19 | (21 << 8), 40, task, reply, 0, 3405, 0, 1, 15, 8};
    if (call(-31, (word)audit, 3, 40, sizeof audit, reply, 0) ||
        audit[5] != 3505 || audit[8] || audit[9] != 8 || audit[15] != pid) return 4;
    for (int i = 11; i <= 14; ++i)
        if (audit[i] != uid) return 5;
    // Only an ordinary app inherits the host's bootstrap service.
    unsigned bootstrap = get_special(task, reply, task_bootstrap);
    if (bootstrap == ~0u || (bootstrap == 0) != init) return 6;
    if (init) {
        int error = special_ports(task, reply);
        if (error) return error;
    }

    char path[1024];
    if (call(336, 2, pid, 11, 0, (word)path, sizeof path) || !equal(path, argv[0])) return 7;
    if (!equal(*apple, init ? "executable_path=/sbin/launchd" : "executable_path=/App/launchd")) return 8;
    if (!equal(path, *apple + sizeof("executable_path=") - 1)) return 9;
    long fd = call(5, (word)path, 0, 0, 0, 0, 0);
    if (fd < 3 || call(92, fd, 50, (word)path, 0, 0, 0) || !equal(path, argv[0])) return 10;
    if (call(5, (word)path, 1, 0, 0, 0, 0) != -30) return 11;
    if (init && call(5, (word)"/App", 0, 0, 0, 0, 0) != -2) return 12;
    return output(1, &pid, sizeof pid) == sizeof pid ? 0 : 13;
}
