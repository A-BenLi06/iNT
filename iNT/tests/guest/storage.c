#include "calls.h"

static long open_file(const char *path, int flags) {
    return call(5, (word)path, flags, 0600, 0, 0, 0);
}
static long read_file(int fd, char *bytes, word n) {
    return call(3, fd, (word)bytes, n, 0, 0, 0);
}
static long close_file(int fd) { return call(6, fd, 0, 0, 0, 0, 0); }

static int has_variable(char **envp, const char *value) {
    for (; *envp; ++envp) {
        const char *a = *envp, *b = value;
        while (*a && *a == *b) { ++a; ++b; }
        if (!*a && !*b) return 1;
    }
    return 0;
}

int main(int argc, char **argv, char **envp) {
    if (argc < 1 || argv[0][0] != '/' || !has_variable(envp, "HOME=/Data") ||
        !has_variable(envp, "CFFIXED_USER_HOME=/Data") || !has_variable(envp, "TMPDIR=/Data/tmp/")) return 1;
    if (open_file("/App/title.txt", 1) != -30) return 2;
    if (call(33, (word)"/App", 5, 0, 0, 0, 0) || call(33, (word)"/App/title.txt", 4, 0, 0, 0, 0) ||
        call(33, (word)"/App/title.txt", 2, 0, 0, 0, 0) != -30 ||
        call(33, (word)"/App/title.txt", 1, 0, 0, 0, 0) != -13 ||
        call(33, (word)"/App/missing", 0, 0, 0, 0, 0) != -2) return 15;
    if (call(466, -2, (word)"Documents", 7, 0x10, 0, 0) ||
        call(466, -1, (word)"Documents", 0, 0, 0, 0) != -9) return 16;
    if (open_file("../outside", 0x201) != -13) return 3;
    if (open_file("/Data/Documents/../../outside", 0x201) != -13) return 4;
    if (open_file("C:\\outside", 0x201) != -13) return 5;
    int fd = open_file("/App/title.txt", 0);
    char buf[64];
    if (fd < 3) return 6;
    long n = read_file(fd, buf, sizeof buf);
    if (n <= 0 || output(1, buf, n) != n) return 7;
    if (output(fd, buf, 1) != -9 || close_file(fd) || close_file(fd) != -9) return 8;

    fd = open_file("/Data/Documents/计数", 0x202);
    if (fd < 3) return 9;
    char value = '0';
    if (read_file(fd, &value, 1) < 0) return 10;
    if (call(199, fd, 0, 0, 0, 0, 0)) return 11;
    if (value == '9') value = '0';
    ++value;
    if (output(fd, &value, 1) != 1 || close_file(fd)) return 12;
    output(1, &value, 1);
    output(1, "\n", 1);
    return 0;
}
