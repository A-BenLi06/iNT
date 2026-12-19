#include "calls.h"

static const char *find(char **apple, const char *name) {
    for (; *apple; ++apple) {
        const char *key = name, *p = *apple;
        while (*key && *p == *key) { ++p; ++key; }
        if (!*key && *p == '=') return p + 1;
    }
    return 0;
}

static word number(const char *s, unsigned index) {
    if (!s) return 0;
    while (index--) {
        while (*s && *s != ',') ++s;
        if (!*s) return 0;
        ++s;
    }
    if (s[0] != '0' || s[1] != 'x') return 0;
    word value = 0;
    for (s += 2; *s && *s != ','; ++s) {
        unsigned digit = *s >= 'a' ? *s - 'a' + 10 : *s - '0';
        if (digit >= 16) return 0;
        value = (value << 4) | digit;
    }
    return value;
}

int main(int argc, char **argv, char **envp, char **apple) {
    (void)argc; (void)envp;
    const char *stack = find(apple, "main_stack");
    if (number(stack, 0) - number(stack, 1) != number(stack, 2) || !number(stack, 1)) return 1;
    word guard = number(find(apple, "stack_guard"), 0);
    if (!guard || (guard & 255) || !number(find(apple, "ptr_munge"), 0)) return 2;
    const char *entropy = find(apple, "malloc_entropy");
    if (number(entropy, 0) == number(entropy, 1)) return 3;
    word th = number(find(apple, "th_port"), 0), task = call(-28, 0, 0, 0, 0, 0, 0);
    if (!th || (word)call(-27, 0, 0, 0, 0, 0, 0) != th) return 4;
    unsigned rights = 0;
    if (call(-18, task, th, 0, 0, 0, 0) ||
        call(-76, task, th, (word)&rights, 0, 0, 0) || rights != 0x10000) return 5;
    if (call(-18, task, th, 0, 0, 0, 0) ||
        call(-76, task, th, (word)&rights, 0, 0, 0) != 15) return 6;
    unsigned char random[256];
    if (call(500, (word)random, 257, 0, 0, 0, 0) != -22 ||
        call(500, 0, 1, 0, 0, 0, 0) != -14 || call(500, 0, 0, 0, 0, 0, 0)) return 7;
    if (call(500, (word)random, sizeof random, 0, 0, 0, 0)) return 8;
    if (!number(find(apple, "dyld_file"), 1)) return 9;
    const char *exe = find(apple, "executable_file");
    if (!number(exe, 1)) return 10;
    if (argv[0][0] == '/') {
        word stat[18];
        if (call(338, (word)argv[0], (word)stat, 0, 0, 0, 0)) return 11;
        if ((unsigned)stat[0] != number(exe, 0) || stat[1] != number(exe, 1)) return 12;
    }
    return output(1, random, sizeof random) == sizeof random ? 0 : 13;
}
