#include "calls.h"

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static long spawn(unsigned *pid, const char *path, const void *actions, char *const *args, char *const *env) {
    return call(244, (word)pid, (word)path, (word)actions, (word)args, (word)env, 0);
}

int main(int argc, char **argv, char **envp) {
    const long pid = call(20, 0, 0, 0, 0, 0, 0);
    if (pid != 1) {
        if (call(39, 0, 0, 0, 0, 0, 0) != 1 || argc != 2 ||
            !same(argv[0], "custom-argv0") || !same(argv[1], "characters \" \\") ||
            !same(envp[0], "BASIC_SPAWN=guest only")) return 1;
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
    if (spawn(&child, "/sbin/spawn-child", 0, args, env) || child <= 1) return 4;
    if (call(7, child, 1, 0, 0, 0, 0) != -14) return 5;
    if (call(400, child, (word)&status, 0, 0, 0, 0) != child || status != (37 << 8)) return 6;
    if (call(7, child, (word)&status, 1, 0, 0, 0) != -10) return 7;
    return 0;
}
