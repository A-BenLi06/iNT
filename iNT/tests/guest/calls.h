#pragma once
typedef unsigned long word;
static inline long call8(long number, word a, word b, word c, word d, word e, word f, word g, word h) {
    register word x0 __asm__("x0") = a;
    register word x1 __asm__("x1") = b;
    register word x2 __asm__("x2") = c;
    register word x3 __asm__("x3") = d;
    register word x4 __asm__("x4") = e;
    register word x5 __asm__("x5") = f;
    register word x6 __asm__("x6") = g;
    register word x7 __asm__("x7") = h;
    register long x16 __asm__("x16") = number;
    __asm__ volatile("svc #0x80\n cneg x0, x0, cs"
                     : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x6), "r"(x7), "r"(x16)
                     : "cc", "memory");
    return (long)x0;
}
static inline long call(long number, word a, word b, word c, word d, word e, word f) {
    return call8(number, a, b, c, d, e, f, 0, 0);
}
static inline long output(int fd, const void *bytes, word length) {
    return call(4, fd, (word)bytes, length, 0, 0, 0);
}

static inline int task_audit_token(unsigned token[8]) {
    unsigned task = call(-28, 0, 0, 0, 0, 0, 0), reply = call(-26, 0, 0, 0, 0, 0, 0);
    unsigned msg[32] = {0x1513, 40, task, reply, 0, 3405, 0, 1, 15, 8};
    if (call(-31, (word)msg, 3, 40, sizeof msg, reply, 0) ||
        msg[5] != 3505 || msg[8] || msg[9] != 8) return 0;
    for (unsigned i = 0; i < 8; ++i) token[i] = msg[10 + i];
    return 1;
}
