// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from iDroid a64df1ce tests/guest/network.c, http(). Use the
// installed Darwin libSystem and a local server, with no SDK or DNS lookup.
enum { AF_INET = 2, AF_INET6 = 30, SOCK_STREAM = 1 };
extern int socket(int, int, int);
extern int connect(int, const void *, unsigned);
extern int getsockname(int, void *, unsigned *);
extern int getpeername(int, void *, unsigned *);
extern long write(int, const void *, unsigned long);
extern long read(int, void *, unsigned long);
extern int close(int);
extern int memcmp(const void *, const void *, unsigned long);

static int http(int fd, const unsigned char *server) {
    if (connect(fd, server, server[0])) return 3;
    unsigned char endpoint[28];
    unsigned length = sizeof endpoint;
    if (getsockname(fd, endpoint, &length) || length != server[0] ||
        endpoint[0] != length || endpoint[1] != server[1] ||
        (!endpoint[2] && !endpoint[3]) || memcmp(endpoint + 4, server + 4, length - 4)) return 4;
    length = sizeof endpoint;
    if (getpeername(fd, endpoint, &length) || length != server[0] ||
        memcmp(endpoint, server, length)) return 5;

    const char request[] = "GET /iuwp HTTP/1.0\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    for (unsigned sent = 0; sent < sizeof request - 1;) {
        long n = write(fd, request + sent, sizeof request - 1 - sent);
        if (n <= 0) return 6;
        sent += n;
    }
    // Force multiple reads even when the server sends everything at once.
    char response[2048];
    unsigned used = 0;
    for (;;) {
        unsigned left = sizeof response - used;
        if (!left) return 7;
        long n = read(fd, response + used, left < 17 ? left : 17);
        if (n < 0) return 8;
        if (!n) break;
        used += n;
    }
    if (used < 13 || (memcmp(response, "HTTP/1.0 200 ", 13) &&
                      memcmp(response, "HTTP/1.1 200 ", 13))) return 9;
    const char body[] = "iUWP HTTP ok\n";
    unsigned i = 13;
    while (i + 4 <= used && memcmp(response + i, "\r\n\r\n", 4)) ++i;
    if (i + 4 + sizeof body - 1 != used || memcmp(response + i + 4, body, sizeof body - 1))
        return 10;
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2 && !(argc == 3 && argv[2][0] == '6' && !argv[2][1])) return 1;
    unsigned port = 0;
    for (const char *p = argv[1]; *p; ++p) {
        if (*p < '0' || *p > '9') return 1;
        port = port * 10 + (*p - '0');
        if (port > 65535) return 1;
    }
    if (!port) return 1;
    // Darwin sockaddr_in and sockaddr_in6 start with length, family and
    // big-endian port. The IPv6 address follows the 32-bit flow info.
    unsigned char v4[16] = {16, AF_INET, port >> 8, port, 127, 0, 0, 1};
    unsigned char v6[28] = {28, AF_INET6, port >> 8, port, [23] = 1};
    const unsigned char *server = argc == 3 ? v6 : v4;
    int fd = socket(server[1], SOCK_STREAM, 0);
    if (fd < 0) return 2;
    int result = http(fd, server);
    if (close(fd) && !result) return 11;
    if (result) return result;
    return write(1, "http ok\n", 8) == 8 ? 0 : 12;
}
