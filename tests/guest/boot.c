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

static int boot_volumes(void) {
    // Darwin statfs64 fields from the two returned mount records.
    char volume[2][2168];
    long count = call(347, 0, 0, 2, 0, 0, 0);
    if ((count != 1 && count != 2) ||
        call(347, (word)volume, sizeof volume[0] - 1, 2, 0, 0, 0) ||
        call(347, (word)volume, sizeof volume[0], 2, 0, 0, 0) != 1 ||
        call(347, (word)volume, sizeof volume, 2, 0, 0, 0) != count ||
        !equal(volume[0] + 72, "apfs") || !equal(volume[0] + 88, "/") || !(volume[0][64] & 1) ||
        call(347, 1, sizeof volume, 2, 0, 0, 0) != -14) return 64;
    struct {
        unsigned short count, reserved;
        unsigned common, volume, directory, file, fork;
    } attr = {5, 0, 4, 0, 0, 0, 0}; // ATTR_CMN_FSID
    unsigned identity[3];
    if (call(220, (word)"/", (word)&attr, (word)identity, sizeof identity, 0, 0) ||
        identity[0] != sizeof identity || identity[2] != 0x1a) return 72;
    if (count == 1) return 0;
    if (call(220, (word)"/var", (word)&attr, (word)identity, sizeof identity, 0, 0) ||
        identity[0] != sizeof identity || identity[1] != 2 || identity[2] != 0x1a) return 73;
    if (!equal(volume[1] + 72, "apfs") || !equal(volume[1] + 88, "/private/var") ||
        (volume[1][64] & 1)) return 65;
    // Write through the short alias and read back through the mount point.
    long fd = call(5, (word)"/var/probe", 0x201, 0600, 0, 0, 0);
    if (fd < 0 || output(fd, "data", 4) != 4 || call(6, fd, 0, 0, 0, 0, 0)) return 66;
    char bytes[5] = {0};
    fd = call(5, (word)"/private/var/probe", 0, 0, 0, 0, 0);
    if (fd < 0 || call(3, fd, (word)bytes, 4, 0, 0, 0) != 4 || !equal(bytes, "data") ||
        call(6, fd, 0, 0, 0, 0, 0) || output(1, bytes, 4) != 4) return 67;
    return 0;
}

static int boot_files(long executable) {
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

static int coalition_lifecycle(void) {
    word resource = 0, jetsam = 0, limit = 1024, n = sizeof limit;
    if (call(458, 1, (word)&resource, 0x400, 0, 0, 0) || resource <= 1 ||
        call(458, 1, (word)&jetsam, 0x410, 0, 0, 0) || !jetsam || jetsam == resource) return 72;
    if (call(532, 1, (word)&resource, (word)&limit, (word)&n, 0, 0) ||
        call(532, 1, (word)&jetsam, (word)&limit, (word)&n, 0, 0) != -22 ||
        call(459, 2, (word)&jetsam, (word)"testname", (word)&n, 0, 0)) return 73;
    limit = 0;
    if (call(532, 1, (word)&resource, (word)&limit, (word)&n, 0, 0) != -22 ||
        call(458, 3, (word)&resource, 0, 0, 0, 0) != -16 ||
        call(458, 2, (word)&resource, 0, 0, 0, 0) ||
        call(458, 2, (word)&resource, 0, 0, 0, 0) != -37 ||
        call(458, 3, (word)&resource, 0, 0, 0, 0) ||
        call(458, 3, (word)&resource, 0, 0, 0, 0) != -3) return 74;
    return 0;
}

static int memory_profile(void) {
    const char product[] = "hw.jetsam_properties_product_type", key[] = "hw.mempath";
    const char path[] = "/test/policy";
    char buf[64];
    word n = sizeof buf;
    long found = call(274, (word)product, sizeof product - 1, (word)buf, (word)&n, 0, 0);
    if (!found) {
        if (!n || n > sizeof buf || buf[n - 1] || output(1, buf, n) != (long)n) return 68;
        if (call(274, (word)product, sizeof product - 1, 0, 0, (word)path, sizeof path) != -1) return 69;
    } else if (found != -2) return 70;
    n = sizeof buf;
    if (call(274, (word)key, sizeof key - 1, 0, 0, (word)path, sizeof path - 1) ||
        call(274, (word)key, sizeof key - 1, (word)buf, (word)&n, 0, 0) ||
        n != sizeof path || !equal(buf, path)) return 71;
    return 0;
}

int main(int argc, char **argv, char **envp, char **apple) {
    (void)envp;
    if (argc != 1 || !argv[0] || argv[1]) return 1;
    long pid = call(20, 0, 0, 0, 0, 0, 0);
    int init = pid == 1;
    if (pid < 1 || call(39, 0, 0, 0, 0, 0, 0) != !init) return 2;
    // PROC_SELFSET_THREADNAME accepts 63 bytes without a trailing NUL.
    const char name[] = "012345678901234567890123456789012345678901234567890123456789012";
    if (call(336, 5, pid, 2, 0, (word)name, sizeof name - 1) ||
        call(336, 5, pid, 2, 0, (word)name, sizeof name) != -63 ||
        call(336, 5, pid + 1, 2, 0, (word)name, 1) != -22 ||
        call(336, 5, pid, 2, 0, 0, 1) != -14 ||
        call(336, 5, pid, 2, 0, 0, 0)) return 76;
    unsigned uid = init ? 0 : 501;
    if (call(24, 0, 0, 0, 0, 0, 0) != uid || call(25, 0, 0, 0, 0, 0, 0) != uid ||
        call(47, 0, 0, 0, 0, 0, 0) != uid || call(43, 0, 0, 0, 0, 0, 0) != uid) return 3;

    // task_info(TASK_AUDIT_TOKEN) must report the same credentials as BSD.
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned audit[8];
    if (!task_audit_token(audit) || audit[5] != pid || !audit[7] ||
        (init && (audit[0] != ~0u || audit[6]))) return 4;
    for (int i = 1; i <= 4; ++i)
        if (audit[i] != uid) return 5;
    if (init) {
        unsigned receive = 0;
        if (call(-16, task, 1, (word)&receive, 0, 0, 0) ||
            call(-21, task, receive, receive, 20, 0, 0)) return 77;
        unsigned message[32] = {19, 24, receive, 0, 0, 996};
        if (call(-31, (word)message, 0x03000003, 24, sizeof message, receive, 0) ||
            message[5] != 996 || message[7] != 52) return 77;
        for (unsigned i = 0; i < 8; ++i)
            if (message[11 + i] != audit[i]) return 77;
        if (call(-25, task, receive, -1, 0, 0, 0)) return 77;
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
    if (init && (error = memory_profile())) return error;
    if (init && (error = coalition_lifecycle())) return error;
    if (init && call(33, (word)path, 1, 0, 0, 0, 0)) return 75;
    if (init && (error = boot_volumes())) return error;
    if (init && (error = boot_files(fd))) return error;
    return output(1, &pid, sizeof pid) == sizeof pid ? 0 : 13;
}
