#include "calls.h"

typedef unsigned u32;
static u32 port;
static long query(u32 *m, u32 dest, u32 id, u32 size, int complex) {
    m[0] = 19 | (21 << 8) | (complex ? 0x80000000 : 0);
    m[1] = size;
    m[2] = dest;
    m[3] = port;
    m[4] = 0;
    m[5] = id;
    if (!complex) { m[6] = 0; m[7] = 1; }
    return call(-31, (word)m, 3, size, 128, port, 0);
}

int main(int argc, char **argv) {
    if (argc > 1) return call(521, 7, 3, 0, 0, (word)"probe reason", 0);
    u32 task = call(-28, 0, 0, 0, 0, 0, 0);
    u32 host = call(-29, 0, 0, 0, 0, 0, 0);
    port = call(-26, 0, 0, 0, 0, 0, 0);
    u32 m[32];
    m[8] = 5; m[9] = 8;
    if (query(m, host, 200, 40, 0) || m[8] || m[9] != 8 || m[10] != 31) return 1;
    m[8] = 0;
    if (query(m, host, 206, 36, 0) || m[6] != 1 || m[9] != 17 << 16) return 2;
    u32 clock = m[7];
    if (query(m, clock, 1000, 24, 0) || m[8] || m[10] >= 1000000000) return 3;
    if (call(-18, task, clock, 0, 0, 0, 0)) return 4;
    m[8] = 0; m[9] = 1;
    if (query(m, task, 3418, 40, 0) || m[6] != 1) return 5;
    u32 sem = m[7];
    if (call(-36, sem, 0, 0, 0, 0, 0) || call(-38, sem, 0, 0, 0, 0, 0) != 49) return 6;
    if (call(-33, sem, 0, 0, 0, 0, 0) || call(-36, sem, 0, 0, 0, 0, 0)) return 7;
    m[6] = 1; m[7] = sem; m[8] = 0; m[9] = 17 << 16;
    if (query(m, task, 3419, 40, 1) || m[8] || !call(-33, sem, 0, 0, 0, 0, 0)) return 8;
    m[8] = 1; m[9] = 16; m[10] = 1; m[11] = 4; m[12] = 1;
    if (query(m, task, 8000, 52, 0) || m[8] != 4) return 9;
    m[8] = 1; m[12] = 0;
    if (query(m, task, 8000, 52, 0) || m[8]) return 10;
    if (query(m, task, 8001, 24, 0) || m[8]) return 11;
    m[8] = 4;
    if (query(m, task, 3409, 36, 0) || !m[7]) return 12;
    u32 bootstrap = m[7];
    if (query(m, bootstrap, 406, 24, 0) || m[7] != bootstrap) return 13;
    m[8] = 10;
    if (query(m, task, 3409, 36, 0) || m[6] != 1 || m[7]) return 25;
    word first, next;
    if (call(-43, task, 4, (word)&first, 0, 0, 0) || !first ||
        call(-43, task, 1, (word)&next, 0, 0, 0) || next != first + 4) return 26;
    u32 recipe[4] = {3, 610, 0, 0}, voucher;
    if (call(-70, host, (word)recipe, sizeof recipe, (word)&voucher, 0, 0) || !voucher) return 14;
    m[8] = 3; m[9] = 4; m[10] = 0; m[11] = 4;
    if (query(m, voucher, 5403, 48, 0) || m[8] || m[9] != 4 || m[10]) return 15;
    word data[7] = {56};
    if (call(366, 1, 2, 16384, (word)data, 56, 0) != 0x400000df || !data[2]) return 16;
    word thread = call(-27, 0, 0, 0, 0, 0, 0);
    if (call(478, 0x20, thread, 0, 0, 0, 0) != (long)data[2]) return 17;
    word pid = call(20, 0, 0, 0, 0, 0, 0), info[7];
    if (pid <= 1 || call(336, 2, pid, 17, 0, (word)info, 56) != 56 || !info[2]) return 18;
    if (call(336, 2, pid+1, 17, 0, (word)info, 56) != -3) return 19;
    m[8] = 15; m[9] = 8;
    if (query(m, task, 3405, 40, 0) || m[8] || m[9] != 8 || m[15] != pid) return 23;
    if (m[11] != call(25, 0, 0, 0, 0, 0, 0) || m[12] != call(43, 0, 0, 0, 0, 0, 0)) return 24;
    if (call(3, 0, (word)m, 1, 0, 0, 0) || call(6, 1, 0, 0, 0, 0, 0)) return 20;
    if (call(5, (word)"/dev/null", 0x20002, 0, 0, 0, 0) != 1) return 21;
    if (output(1, "discard", 7) != 7 || call(199, 1, 2, 0, 0, 0, 0)) return 22;
    return 0;
}
