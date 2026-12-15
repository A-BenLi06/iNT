// Freestanding MH_DYLINKER ABI probe. Read KernelArgs and locate the main
// program's LC_MAIN. No imports, rebasing or framework initialization.
.text
.p2align 2
_start:
    mov x9, sp
    tst x9, #15
    b.ne Lbad
    ldp x10, x0, [sp]
    cbz x0, Lbad
    add x1, sp, #16
    add x2, x1, x0, lsl #3
    ldr x11, [x2], #8
    cbnz x11, Lbad
    mov x3, x2
Lenv:
    ldr x11, [x3], #8
    cbnz x11, Lenv
    ldr x11, [x3]
    cbz x11, Lbad
    ldrb w11, [x11]
    cmp w11, #101  // executable_path=
    b.ne Lbad
    ldr w11, [x10, #16]
    add x12, x10, #32
    mov w13, #0x28
    movk w13, #0x8000, lsl #16
Lnext:
    cbz w11, Lbad
    ldp w14, w15, [x12]
    cmp w14, w13
    b.eq Lmain
    add x12, x12, x15
    sub w11, w11, #1
    b Lnext
Lmain:
    ldr x12, [x12, #8]
    add x12, x10, x12
    blr x12
    b Lexit
Lbad:
    mov x0, #91
Lexit:
    mov x16, #1
    svc #0x80
