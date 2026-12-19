// SPDX-License-Identifier: GPL-3.0-only
#include <stddef.h>
#include <stdint.h>

typedef uint32_t mach_port_t;
typedef struct {
    uint32_t bits, size;
    mach_port_t remote, local, voucher;
    int32_t id;
} MachHeader;

enum { receiveMessage = 0x2, receiveTimeout = 0x100 };

extern uint32_t notify_register_mach_port(const char *, mach_port_t *, int, int *);
extern uint32_t notify_register_check(const char *, int *);
extern uint32_t notify_set_state(int, uint64_t);
extern uint32_t notify_get_state(int, uint64_t *);
extern uint32_t notify_post(const char *);
extern uint32_t notify_cancel(int);
extern int mach_msg(MachHeader *, uint32_t, uint32_t, uint32_t, mach_port_t, uint32_t, mach_port_t);
extern int printf(const char *, ...);
extern int fflush(void *);
extern int strcmp(const char *, const char *);

// The WSM Phase 4 firmware test uses this same state value.
static const uint64_t expected = 4198461;

static uint32_t status(const char *call, uint32_t result) {
    printf("%s status=%u\n", call, result);
    fflush(NULL);
    return result;
}

static int read_state(int token) {
    uint64_t received = 0;
    if (status("get", notify_get_state(token, &received))) return 1;
    printf("state=%llu\n", (unsigned long long)received);
    fflush(NULL);
    return received != expected;
}

static int post(const char *name) {
    int token = -1;
    if (status("register-check", notify_register_check(name, &token)) || token < 0) return 20;
    int result = 0;
    if (status("set", notify_set_state(token, expected))) result = 21;
    else if (read_state(token)) result = 22;
    else if (status("post", notify_post(name))) result = 23;
    uint32_t cancelled = status("cancel", notify_cancel(token));
    if (result) return result;
    return cancelled ? 24 : 0;
}

static int listen(const char *name) {
    mach_port_t port = 0;
    int token = -1;
    if (status("register-mach", notify_register_mach_port(name, &port, 0, &token))) return 30;
    if (!port || token < 0) return 31;
    printf("registered port=%u token=%d\n", port, token);
    fflush(NULL);

    struct { MachHeader header; uint64_t trailer[8]; } message = {0};
    int receive = mach_msg(&message.header, receiveMessage | receiveTimeout, 0,
                           sizeof message, port, 15000, 0);
    int result = 0;
    if (status("receive", (uint32_t)receive)) result = 32;
    else if (message.header.id != token || message.header.local != port) result = 33;
    else if (read_state(token)) result = 34;
    uint32_t cancelled = status("cancel", notify_cancel(token));
    if (result) return result;
    return cancelled ? 35 : 0;
}

int main(int argc, char **argv) {
    if (argc != 3) return 64;
    if (!strcmp(argv[1], "post")) return post(argv[2]);
    if (!strcmp(argv[1], "listen")) return listen(argv[2]);
    return 64;
}
