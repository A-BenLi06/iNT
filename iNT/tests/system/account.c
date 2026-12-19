// Darwin LP64 pwd.h. Exercise the installed libSystem's account lookup
// and its POSIX file APIs against the same virtual mobile account.
struct passwd {
    char *pw_name, *pw_passwd;
    unsigned pw_uid, pw_gid;
    long pw_change;
    char *pw_class, *pw_gecos, *pw_dir, *pw_shell;
    long pw_expire;
};
extern struct passwd *getpwuid(unsigned);
extern struct passwd *getpwnam(const char *);
extern int strcmp(const char *, const char *);
extern int strncmp(const char *, const char *, unsigned long);
extern void *malloc(unsigned long);
extern void free(void *);
extern int access(const char *, int);
extern int open(const char *, int, ...);
extern long lseek(int, long, int);
extern long read(int, void *, unsigned long);
extern long pread(int, void *, unsigned long, long);
extern int close(int);

enum { O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, R_OK = 4, W_OK = 2 };
enum { SEEK_SET, SEEK_CUR, SEEK_END };

static int mobile(const struct passwd *pw) {
    return pw && pw->pw_uid == 501 && pw->pw_gid == 501 &&
           pw->pw_name && !strcmp(pw->pw_name, "mobile") &&
           pw->pw_dir && !strcmp(pw->pw_dir, "/Data");
}

int main(void) {
    const char *path = "/etc/passwd";
    if (access(path, R_OK) || !access(path, W_OK)) return 1;
    if (open(path, O_WRONLY) != -1 || open(path, O_RDWR) != -1) return 2;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 3;
    long size = lseek(fd, 0, SEEK_END);
    if (size < 7 || lseek(fd, 0, SEEK_SET)) return 4;
    char *text = malloc(size);
    if (!text || read(fd, text, size) != size) return 5;

    // The mobile entry can follow comments or other accounts.
    long pos = 0;
    for (; pos <= size - 7; ++pos)
        if ((!pos || text[pos - 1] == '\n') && !strncmp(text + pos, "mobile:", 7)) break;
    free(text);
    if (pos > size - 7) return 6;
    char name[7] = {0};
    if (pread(fd, name, 4, pos + 2) != 4 || strcmp(name, "bile") ||
        lseek(fd, 0, SEEK_CUR) != size) return 7;
    if (read(fd, name, 1) || pread(fd, name, 1, size + 1) ||
        pread(fd, name, 1, -1) != -1) return 8;
    if (lseek(fd, pos, SEEK_SET) != pos || read(fd, name, 6) != 6 ||
        strcmp(name, "mobile") || close(fd)) return 9;

    // libc may reuse the same storage for both results.
    if (!mobile(getpwuid(501))) return 10;
    if (!mobile(getpwnam("mobile"))) return 11;
    return 0;
}
