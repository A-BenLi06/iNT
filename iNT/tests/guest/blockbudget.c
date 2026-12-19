// Exact A64 instruction count independent of the compiler's prologue.
// 260 blocks of 130 instructions cross both inline accounting limits.
// The final SVC returns to the guest without ending uc_emu_start.
__attribute__((naked)) int main(void) {
    __asm__ volatile(
        "mov w1, #260\n"
        "1: .rept 128\n"
        "nop\n"
        ".endr\n"
        "subs w1, w1, #1\n"
        "b.ne 1b\n"
        "mov x16, #20\n" // getpid
        "svc #0x80\n"
        "mov x0, #42\n"
        "ret\n");
}
