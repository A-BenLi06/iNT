// SPDX-License-Identifier: GPL-3.0-only
// Span three 16 KiB pages and verify the zero-filled portion of the segment.
static volatile unsigned char data[32769] __attribute__((aligned(16384))) = {
    [0] = 13, [16383] = 24, [16384] = 35, [32768] = 46
};
static volatile unsigned char bss[16384];

int main(void) {
    if (data[0] != 13 || data[16383] != 24 || data[16384] != 35 || data[32768] != 46) return 1;
    data[0] = 2;
    data[16383] = 3;
    if (data[16384] != 35 || data[32768] != 46) return 2;
    data[16384] = 4;
    if (data[0] != 2 || data[16383] != 3 || data[16384] != 4 || data[32768] != 46) return 3;
    for (unsigned i = 0; i < sizeof bss; i++)
        if (bss[i] != 0) return 4;
    return 0;
}
