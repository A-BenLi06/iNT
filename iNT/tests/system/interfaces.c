// SPDX-License-Identifier: MIT
// Copyright (c) 2026 ioswine contributors. See third_party/ioswine/LICENSE.
// Adapted from ioswine 6abc931e tests/apps/NetProbe/main.m, interface_probe.
// Exercise the installed libSystem without opening a network connection.
struct ifaddrs {
    struct ifaddrs *next;
    char *name;
    unsigned flags;
    const unsigned char *addr, *mask, *destination;
    void *data;
};
struct addrinfo {
    int flags, family, socktype, protocol;
    unsigned length;
    char *canon;
    const unsigned char *addr;
    struct addrinfo *next;
};
_Static_assert(sizeof(struct addrinfo) == 48, "Darwin LP64 addrinfo");
extern int getifaddrs(struct ifaddrs **);
extern void freeifaddrs(struct ifaddrs *);
extern unsigned if_nametoindex(const char *);
extern char *if_indextoname(unsigned, char *);
extern int getaddrinfo(const char *, const char *, const struct addrinfo *, struct addrinfo **);
extern void freeaddrinfo(struct addrinfo *);
extern int inet_pton(int, const char *, void *);
extern int strcmp(const char *, const char *);
extern int memcmp(const void *, const void *, unsigned long);
extern long write(int, const void *, unsigned long);

enum { AF_INET = 2, AF_LINK = 18, AF_INET6 = 30, IFF_UP = 1, IFF_LOOPBACK = 8 };
enum { SOCK_STREAM = 1, IPPROTO_TCP = 6 };

static int check(const struct ifaddrs *list) {
    unsigned link = 0, ipv4 = 0, ipv6 = 0;
    for (const struct ifaddrs *i = list; i; i = i->next) {
        if (!i->name || strcmp(i->name, "lo0") || !i->addr) return 2;
        if ((i->flags & (IFF_UP | IFF_LOOPBACK)) != (IFF_UP | IFF_LOOPBACK)) return 3;
        const unsigned char *a = i->addr, *mask = i->mask;
        switch (a[1]) {
        case AF_LINK:
            // sockaddr_dl carries the index, IFT_LOOP and the unpadded name.
            if (a[0] < 11 || a[2] != 1 || a[3] || a[4] != 0x18 ||
                a[5] != 3 || a[6] || memcmp(a + 8, "lo0", 3)) return 4;
            ++link;
            break;
        case AF_INET:
            if (a[0] != 16 || memcmp(a + 4, "\x7f\0\0\1", 4) ||
                !mask || mask[0] != 16 || memcmp(mask + 4, "\xff\0\0\0", 4)) return 5;
            ++ipv4;
            break;
        case AF_INET6:
            if (a[0] != 28 || !mask || mask[0] != 28) return 6;
            for (unsigned j = 8; j < 24; ++j)
                if (a[j] != (j == 23) || mask[j] != 0xff) return 7;
            ++ipv6;
            break;
        default: return 8;
        }
    }
    return link == 1 && ipv4 == 1 && ipv6 == 1 ? 0 : 9;
}

static int check_localhost(const struct addrinfo *list) {
    // Address selection may put either family first. Check every endpoint.
    int ipv4 = 0, ipv6 = 0;
    for (const struct addrinfo *i = list; i; i = i->next) {
        if (i->socktype != SOCK_STREAM || i->protocol != IPPROTO_TCP) return 15;
        const unsigned char *a = i->addr;
        if (!a || i->length < 4 || a[0] != i->length || a[1] != i->family ||
            a[2] != 0 || a[3] != 80) return 16;
        if (i->family == AF_INET) {
            if (i->length != 16 || memcmp(a + 4, "\x7f\0\0\1", 4)) return 17;
            ipv4 = 1;
        } else if (i->family == AF_INET6) {
            if (i->length != 28) return 18;
            for (unsigned j = 8; j < 28; ++j)
                if (a[j] != (j == 23)) return 18; // ::1 with scope ID zero
            ipv6 = 1;
        } else return 19;
    }
    return ipv4 && ipv6 ? 0 : 20;
}

int main(int argc, char **argv) {
    struct ifaddrs *list = 0;
    if (getifaddrs(&list) || !list) return 1;
    int result = check(list);
    freeifaddrs(list);
    if (result) return result;
    char name[16];
    if (if_nametoindex("lo0") != 1) return 10;
    if (if_indextoname(1, name) != name || strcmp(name, "lo0")) return 11;
    if (if_nametoindex("en0") || if_indextoname(2, name)) return 12;

    const struct addrinfo hints = {.socktype = SOCK_STREAM};
    struct addrinfo *answers = 0;
    if (getaddrinfo("localhost", "80", &hints, &answers) || !answers) return 14;
    result = check_localhost(answers);
    freeaddrinfo(answers);
    if (result) return result;
    if (argc == 3) {
        // Resolve an additional name through the unmodified libinfo client.
        unsigned char ip[4];
        if (inet_pton(AF_INET, argv[2], ip) != 1) return 21;
        answers = 0;
        const struct addrinfo v4 = {.family = AF_INET, .socktype = SOCK_STREAM};
        if (getaddrinfo(argv[1], "80", &v4, &answers) || !answers) return 22;
        int found = 0;
        for (const struct addrinfo *item = answers; item; item = item->next) {
            if (item->family == AF_INET && item->addr && item->length == 16 &&
                item->addr[3] == 80 && !memcmp(item->addr + 4, ip, 4)) found = 1;
        }
        freeaddrinfo(answers);
        if (!found) return 23;
    }
    static const char ok[] = "interfaces ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 13;
}
