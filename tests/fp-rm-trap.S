/*
 * Illegal-instruction traps for scalar FP instructions with reserved
 * rounding modes (rm = 5-7).
 *
 * F leaves a reserved static rm, or the dynamic mode (rm=7) while frm
 * holds a reserved value, reserved; rv32emu raises an illegal-instruction
 * trap.  Each test case verifies:
 *   - exactly one trap taken
 *   - mcause == 2 (illegal instruction)
 *   - mepc == address of the faulting instruction
 *   - destination register (ft0, or t3 for fcvt.w[u]) unchanged
 *     (precise exception)
 *   - fflags unchanged: preset to a non-zero sentinel, so a flag that is
 *     raised or cleared is caught (SoftFloat not called)
 *
 * Cases 5 and 6 are control cases: legal variants that must not trap.
 * Case 36 writes the reserved frm through fcsr instead of frm. Cases 37 and 38
 * run one fadd.s, at one address, through frm 0, 5 and 0 many times. Neither
 * JIT tier translates FP instructions yet, so this runs in the interpreter; it
 * becomes a guard against fixing the dynamic mode at compile time once one
 * does.
 *
 * A failing case exits with its own status and prints "FP rounding trap FAIL".
 */
    .option norelax

    .equ SYSWRITE,    64
    .equ SYSEXIT,     93
    .equ ILLEGAL_INSN, 2
    .equ FP_ONE,      0x3f800000    /* 1.0f */
    .equ FP_TWO,      0x40000000    /* 2.0f */
    .equ FP_THREE,    0x40400000    /* 3.0f (1.0+2.0) */
    .equ FP_LARGE,    0x4b800000    /* 2^24 = 16777216.0f; 2^24+1.0 is inexact */
    .equ FP_SENTINEL, 0xdeadbeef    /* NaN, written to ft0 before must-trap */
    .equ INT_SENTINEL, 0x5a5a5a5a   /* written to t3 before must_fp_trap_x */
    /* DZ|UF: the set bits catch a clear, and NX/NV/OF stay clear to catch a
     * write, such as the NX that case 8 would raise if it ran.
     */
    .equ FFLAGS_SENTINEL, 0x0a
    .equ FRM_ROUNDS, 4096   /* passes over frm_seq */

/*
 * must_fp_trap id, insn: insn must raise exactly one illegal-instruction trap.
 * Loads FP_SENTINEL into ft0 and FFLAGS_SENTINEL into fflags before the
 * instruction. Checks trap count, mcause, mepc, ft0 and fflags unchanged.
 */
.macro must_fp_trap id, insn:vararg
    li   s1, \id
    li   t0, FP_SENTINEL
    fmv.w.x ft0, t0
    csrwi fflags, FFLAGS_SENTINEL
    addi s2, s10, 1
1:
    \insn
    bne  s10, s2, fail
    li   t0, ILLEGAL_INSN
    bne  s11, t0, fail
    la   t0, 1b
    bne  s8, t0, fail
    fmv.x.w t0, ft0
    li   t1, FP_SENTINEL
    bne  t0, t1, fail
    csrr t0, fflags
    li   t1, FFLAGS_SENTINEL
    bne  t0, t1, fail
.endm

/*
 * must_fp_trap_x id, insn: as must_fp_trap, for an insn whose destination is
 * the integer register t3, which must be unchanged as well.
 */
.macro must_fp_trap_x id, insn:vararg
    li   t3, INT_SENTINEL
    must_fp_trap \id, \insn
    li   t1, INT_SENTINEL
    bne  t3, t1, fail
.endm

/* must_fp_notrap id, insn: insn must not trap. */
.macro must_fp_notrap id, insn:vararg
    li   s1, \id
    mv   s2, s10
    \insn
    bne  s10, s2, fail
.endm

    .data
frm_seq:
    .byte 0, 5, 0
ok_msg:
    .ascii "FP rounding trap OK\n"
    .equ ok_len, . - ok_msg
fail_msg:
    .ascii "FP rounding trap FAIL\n"
    .equ fail_len, . - fail_msg

    .text
    .global _start
_start:
    la   t0, handler
    csrw mtvec, t0
    li   s10, 0                 /* traps taken */

    /* ft1 = 1.0, ft2 = 2.0, ft3 = 1.0 (sources; never the destination) */
    li   t0, FP_ONE
    fmv.w.x ft1, t0
    fmv.w.x ft3, t0
    li   t0, FP_TWO
    fmv.w.x ft2, t0

    /* Case 1: static rm=0b101 (reserved), fadd.s ft0,ft1,ft2 rm=5 */
    must_fp_trap 1, .word 0x0020D053

    /* Case 2: static rm=0b110 (reserved), fadd.s ft0,ft1,ft2 rm=6 */
    must_fp_trap 2, .word 0x0020E053

    /* Case 3: dynamic rm, frm=5 (reserved) */
    csrwi frm, 5
    must_fp_trap 3, fadd.s ft0, ft1, ft2
    csrwi frm, 0

    /* Case 4: dynamic rm=7 reads reserved frm=7. */
    csrwi frm, 7
    must_fp_trap 4, fadd.s ft0, ft1, ft2
    csrwi frm, 0

    /* Case 5: control — static rtz (rm=1) while frm=5; static rm wins, no trap */
    csrwi frm, 5
    must_fp_notrap 5, fadd.s ft0, ft1, ft2, rtz
    csrwi frm, 0
    fmv.x.w t0, ft0
    li   t1, FP_THREE
    bne  t0, t1, fail

    /* Case 6: control — dynamic rm, frm=0 (rne); no trap. Clear ft0  */
    fmv.w.x ft0, zero
    must_fp_notrap 6, fadd.s ft0, ft1, ft2
    fmv.x.w t0, ft0
    li   t1, FP_THREE
    bne  t0, t1, fail

    /* Case 7: R4-type fmadd.s, dynamic rm, frm=6 (reserved) */
    csrwi frm, 6
    must_fp_trap 7, fmadd.s ft0, ft1, ft2, ft3
    csrwi frm, 0

    /* Case 8: inexact operands — 2^24 + 1.0 would set NX if executed, so the
     * unchanged-fflags check in must_fp_trap sees a write, not just the
     * unchanged-destination check.
     */
    li   t0, FP_LARGE
    fmv.w.x ft4, t0
    csrwi frm, 5
    must_fp_trap 8, fadd.s ft0, ft4, ft1
    csrwi frm, 0

    /* Cases 9+: every instruction with an rm field, at static rm=5. Each has
     * its own handler, so a handler that skips the check fails here. The
     * operands are .insn r OPCODE, rm, funct7, rd, rs1, rs2 (or r4 ..., fmt).
     */
    must_fp_trap 9,  .insn r OP_FP, 5, 0x04, ft0, ft1, ft2   /* fsub.s */
    must_fp_trap 10, .insn r OP_FP, 5, 0x08, ft0, ft1, ft2   /* fmul.s */
    must_fp_trap 11, .insn r OP_FP, 5, 0x0c, ft0, ft1, ft2   /* fdiv.s */
    must_fp_trap 12, .insn r OP_FP, 5, 0x2c, ft0, ft1, x0    /* fsqrt.s */
    must_fp_trap_x 13, .insn r OP_FP, 5, 0x60, t3, ft1, x0   /* fcvt.w.s */
    must_fp_trap_x 14, .insn r OP_FP, 5, 0x60, t3, ft1, x1   /* fcvt.wu.s */
    must_fp_trap 15, .insn r OP_FP, 5, 0x68, ft0, t3, x0     /* fcvt.s.w */
    must_fp_trap 16, .insn r OP_FP, 5, 0x68, ft0, t3, x1     /* fcvt.s.wu */
    must_fp_trap 17, .insn r4 MADD, 5, 0, ft0, ft1, ft2, ft3  /* fmadd.s */
    must_fp_trap 18, .insn r4 MSUB, 5, 0, ft0, ft1, ft2, ft3  /* fmsub.s */
    must_fp_trap 19, .insn r4 NMSUB, 5, 0, ft0, ft1, ft2, ft3 /* fnmsub.s */
    must_fp_trap 20, .insn r4 NMADD, 5, 0, ft0, ft1, ft2, ft3 /* fnmadd.s */

    /* Case 36: frm=5 written through fcsr, with fflags in the same write */
    li   t0, (5 << 5) | FFLAGS_SENTINEL
    csrw fcsr, t0
    must_fp_trap 36, fadd.s ft0, ft1, ft2
    csrwi frm, 0

    /* Cases 37-38: the same fadd.s with frm cycling 0, 5, 0. Exit 37 means it
     * ran under frm=5, exit 38 that it trapped, or computed wrongly, under 0.
     */
    li   s4, FRM_ROUNDS
3:
    la   s3, frm_seq
    li   s5, 3
4:
    lbu  t0, 0(s3)
    csrw frm, t0
    fmv.w.x ft0, zero
    csrwi fflags, FFLAGS_SENTINEL
    mv   s2, s10
5:
    fadd.s ft0, ft1, ft2
    beqz t0, 6f
    li   s1, 37
    addi s2, s2, 1
    bne  s10, s2, fail
    li   t1, ILLEGAL_INSN
    bne  s11, t1, fail
    la   t1, 5b
    bne  s8, t1, fail
    fmv.x.w t1, ft0
    bnez t1, fail
    csrr t1, fflags
    li   t2, FFLAGS_SENTINEL
    bne  t1, t2, fail
    j    7f
6:
    li   s1, 38
    bne  s10, s2, fail
    fmv.x.w t1, ft0
    li   t2, FP_THREE
    bne  t1, t2, fail
7:
    addi s3, s3, 1
    addi s5, s5, -1
    bnez s5, 4b
    addi s4, s4, -1
    bnez s4, 3b
    csrwi frm, 0
#ifdef __riscv_d
    must_fp_trap 21, .insn r OP_FP, 5, 0x01, ft0, ft1, ft2   /* fadd.d */
    must_fp_trap 22, .insn r OP_FP, 5, 0x05, ft0, ft1, ft2   /* fsub.d */
    must_fp_trap 23, .insn r OP_FP, 5, 0x09, ft0, ft1, ft2   /* fmul.d */
    must_fp_trap 24, .insn r OP_FP, 5, 0x0d, ft0, ft1, ft2   /* fdiv.d */
    must_fp_trap 25, .insn r OP_FP, 5, 0x2d, ft0, ft1, x0    /* fsqrt.d */
    must_fp_trap 26, .insn r OP_FP, 5, 0x20, ft0, ft1, x1    /* fcvt.s.d */
    must_fp_trap 27, .insn r OP_FP, 5, 0x21, ft0, ft1, x0    /* fcvt.d.s */
    must_fp_trap_x 28, .insn r OP_FP, 5, 0x61, t3, ft1, x0   /* fcvt.w.d */
    must_fp_trap_x 29, .insn r OP_FP, 5, 0x61, t3, ft1, x1   /* fcvt.wu.d */
    must_fp_trap 30, .insn r OP_FP, 5, 0x69, ft0, t3, x0     /* fcvt.d.w */
    must_fp_trap 31, .insn r OP_FP, 5, 0x69, ft0, t3, x1     /* fcvt.d.wu */
    must_fp_trap 32, .insn r4 MADD, 5, 1, ft0, ft1, ft2, ft3  /* fmadd.d */
    must_fp_trap 33, .insn r4 MSUB, 5, 1, ft0, ft1, ft2, ft3  /* fmsub.d */
    must_fp_trap 34, .insn r4 NMSUB, 5, 1, ft0, ft1, ft2, ft3 /* fnmsub.d */
    must_fp_trap 35, .insn r4 NMADD, 5, 1, ft0, ft1, ft2, ft3 /* fnmadd.d */
#endif

    li   a0, 1
    la   a1, ok_msg
    li   a2, ok_len
    li   a7, SYSWRITE
    ecall
    li   a0, 0
    j    exit

fail:
    li   a0, 1
    la   a1, fail_msg
    li   a2, fail_len
    li   a7, SYSWRITE
    ecall
    mv   a0, s1
exit:
    li   a7, SYSEXIT
    ecall

    /* Record the exception and resume after the faulting instruction. */
    .balign 4
handler:
    addi s10, s10, 1
    csrr s11, mcause
    csrr s8, mepc
    addi t6, s8, 4
    csrw mepc, t6
    mret
