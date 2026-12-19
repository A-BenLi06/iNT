// Copy the four instructions into each engine's Windows exception callback.
// The two literals are filled in after copying. All loads are PC-relative.
.section .rdata,"dr"
.p2align 3
.globl iuwp_veh_arm64
iuwp_veh_arm64:
    bti c
    ldr x1, 1f
    ldr x16, 2f
    br x16
1:  .quad 0
2:  .quad 0
