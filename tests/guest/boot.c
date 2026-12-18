#include "calls.h"

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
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
    unsigned bootstrap[32] = {19 | (21 << 8), 36, task, reply, 0, 3409, 0, 1, 4};
    if (call(-31, (word)bootstrap, 3, 36, sizeof bootstrap, reply, 0) ||
        bootstrap[5] != 3509 || bootstrap[6] != 1 || (bootstrap[7] == 0) != init) return 6;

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
