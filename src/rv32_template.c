/* RV32I Base Instruction Set
 *
 * Conforming to the instructions specified in chapter 2 of the RISC-V
 * unprivileged specification version 20191213.
 */

/* Interpreter instruction implementations
 *
 * This file contains the purely semantic implementations of RISC-V instructions
 * for the interpreter. It uses the RVOP macro to define the behavior of each
 * instruction by directly manipulating the emulator state.
 *
 * Architecture:
 * - RVOP(name, { body }): Defines an interpreter handler function.
 * - Parameters: rv (emulator state), ir (decoded instruction),
 *   cycle (cycle counter), PC (program counter).
 * - Return: 'bool' indicating whether to continue execution.
 *
 * Example:
 *   RVOP(addi, { rv->X[ir->rd] = rv->X[ir->rs1] + ir->imm; })
 *
 * Implementation notes:
 * - Changes to instruction semantics should be applied here, while JIT-specific
 *   optimizations should be applied in src/rv32_jit.c.
 */

/* Internal */
RVOP(nop, { rv->X[rv_reg_zero] = 0; })

/* LUI is used to build 32-bit constants and uses the U-type format. LUI
 * places the U-immediate value in the top 20 bits of the destination
 * register rd, filling in the lowest 12 bits with zeros. The 32-bit
 * result is sign-extended to 64 bits.
 */
RVOP(lui, { rv->X[ir->rd] = ir->imm; })

/* Probe a chained target before following it: charge the cache access, record
 * the target for loop detection, and leave the interpreter once the target is
 * hot enough for the JIT to own it.
 *
 * Every branch form shares this, so a compressed branch profiles a target
 * exactly as its uncompressed counterpart does. In user mode the loop tracker
 * is fed even on a cache miss, since a repeated program counter proves a cycle
 * whether or not the destination has been translated yet; system mode has to
 * confirm the address space first, so an untranslated target is skipped, and
 * probes only one chained branch in PROBE_INTERVAL (see emulate.c). Once a
 * cycle has been found for this dispatch, further probes cannot change
 * profiling.
 *
 * A packed build chains only into blocks T1 cannot compile, so it leaves the
 * chain at any other target, charging the access as rv_step() profiles it.
 */
#if RV32_HAS_PACKED_TAIL
#define RVOP_PROBE_TARGET(target, target_pc, hot_label)              \
    do {                                                             \
        if ((target)->impl == do_enter_dispatch) {                   \
            cache_get_with_freq(rv->block_cache, (target_pc), true); \
            goto hot_label;                                          \
        }                                                            \
        if (!has_loops && set_probe(&pc_set, (target_pc)))           \
            has_loops = true;                                        \
    } while (0)
#else
#if RV32_HAS(SYSTEM)
#define RVOP_PROBE_SAMPLE              \
    if (++probe_tick % PROBE_INTERVAL) \
        break;
#define RVOP_PROBE_HOT (THRESHOLD / PROBE_INTERVAL)
#define RVOP_PROBE_CONTEXT(blk)            \
    if (!block_matches_context(rv, (blk))) \
        break;
#else
#define RVOP_PROBE_SAMPLE
#define RVOP_PROBE_HOT THRESHOLD
#define RVOP_PROBE_CONTEXT(blk)
#endif
#define RVOP_PROBE_TARGET(target, target_pc, hot_label)              \
    do {                                                             \
        RVOP_PROBE_SAMPLE                                            \
        cache_lookup_t lookup =                                      \
            cache_get_with_freq(rv->block_cache, (target_pc), true); \
        RVOP_PROBE_CONTEXT((const block_t *) lookup.value)           \
        if (!has_loops && set_probe(&pc_set, (target_pc)))           \
            has_loops = true;                                        \
        if (lookup.freq >= RVOP_PROBE_HOT)                           \
            goto hot_label;                                          \
    } while (0)
#endif

/* AUIPC is used to build pc-relative addresses and uses the U-type format.
 * AUIPC forms a 32-bit offset from the 20-bit U-immediate, filling in the
 * lowest 12 bits with zeros, adds this offset to the address of the AUIPC
 * instruction, then places the result in register rd.
 */
RVOP(auipc, { rv->X[ir->rd] = ir->imm + PC; })

/* JAL: Jump and Link
 * store successor instruction address into rd.
 * add next J imm (offset) to pc.
 */
RVOP(jal, {
    const uint32_t pc = PC;
    /* Jump */
    PC += ir->imm;

#if !RV32_HAS(EXT_C)
    RV_EXC_BRANCH_MISALIGN(pc);
#endif
    /* link with return address */
    if (ir->rd)
        rv->X[ir->rd] = pc + 4;
    struct rv_insn *taken = ir->branch_taken;
    if (taken) {
#if RV32_HAS(JIT)
        IIF(RV32_HAS(SYSTEM)(if (!rv->trap_cnt && !reloc_enable_mmu), ))
        {
            RVOP_PROBE_TARGET(taken, PC, end_op);
        }
#endif
#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            /* The last_pc should only be updated when not in the trap path.
             * Updating it during the trap path could lead to incorrect
             * block chaining in rv_step(). Specifically, an interrupt might
             * occur before locating the previous block with last_pc, and
             * since __trap_handler() uses the same RVOP, the last_pc could
             * be updated incorrectly during the trap path.
             *
             * This rule also applies to same statements elsewhere in this
             * file.
             */
            RVOP_CHAIN_TAIL(rv, taken, cycle, PC);
        }
    }
    goto end_op;
})

/* The branch history table records historical data pertaining to indirect jump
 * targets. This functionality alleviates the need to invoke block_find() and
 * incurs overhead only when the indirect jump targets are not previously
 * recorded. Additionally, this table lets the interpreter fast-path indirect
 * jumps without repeatedly calling block_find().
 */
#if !RV32_HAS(JIT)
#define LOOKUP_OR_UPDATE_BRANCH_HISTORY_TABLE()                                \
    /*                                                                         \
     * Direct-mapped branch history table lookup.                              \
     *                                                                         \
     * When handling trap, the branch history table should not be lookup since \
     * it causes return from the trap_handler.                                 \
     *                                                                         \
     * In addition, before relocate_enable_mmu, the block maybe retranslated,  \
     * thus the branch history lookup table should not be updated too.         \
     */                                                                        \
    IIF(RV32_HAS(GDBSTUB)(if (!rv->debug_mode), ))                             \
    {                                                                          \
        IIF(RV32_HAS(SYSTEM)(if (!rv->trap_cnt && !reloc_enable_mmu), ))       \
        {                                                                      \
            /* Direct-mapped lookup: O(1) instead of O(n) linear search */     \
            const uint32_t bht_idx = (PC >> 2) & (HISTORY_SIZE - 1);           \
            struct rv_insn *target = ir->branch_table->target[bht_idx];        \
            if (ir->branch_table->PC[bht_idx] == PC && target) {               \
                RVOP_CHAIN_TAIL(rv, target, cycle, PC);                        \
                goto end_op; /* deadline exit needs no second lookup */        \
            }                                                                  \
            block_t *block = block_find(&rv->block_map, rv, PC);               \
            if (block) {                                                       \
                /* Direct replacement at computed index */                     \
                ir->branch_table->PC[bht_idx] = PC;                            \
                ir->branch_table->target[bht_idx] = block->ir_head;            \
                RVOP_CHAIN_TAIL(rv, block->ir_head, cycle, PC);                \
            }                                                                  \
        }                                                                      \
    }
#else
#define LOOKUP_OR_UPDATE_BRANCH_HISTORY_TABLE()                          \
    IIF(RV32_HAS(SYSTEM))(if (!rv->trap_cnt && !reloc_enable_mmu), )     \
    {                                                                    \
        cache_lookup_t lookup =                                          \
            cache_get_with_freq(rv->block_cache, PC, true);              \
        block_t *block = (block_t *) lookup.value;                       \
        /* A block of another address space, or one a flush invalidated, \
         * must go back through the dispatcher to be rebuilt.            \
         */                                                              \
        if (block_matches_context(rv, block)) {                          \
            bht_record_target(ir->branch_table, PC, rv->csr_satp);       \
            if (lookup.freq >= THRESHOLD)                                \
                goto end_op;                                             \
            RVOP_CHAIN_TAIL(rv, block->ir_head, cycle, PC);              \
        }                                                                \
    }
#endif

/* The indirect jump instruction JALR uses the I-type encoding. The target
 * address is obtained by adding the sign-extended 12-bit I-immediate to the
 * register rs1, then setting the least-significant bit of the result to zero.
 * The address of the instruction following the jump (pc+4) is written to
 * register rd. Register x0 can be used as the destination if the result is
 * not required.
 */
RVOP(jalr, {
    const uint32_t pc = PC;
    /* jump */
    PC = (rv->X[ir->rs1] + ir->imm) & ~1U;

#if !RV32_HAS(EXT_C)
    RV_EXC_BRANCH_MISALIGN(pc);
#endif
    /* link */
    if (ir->rd)
        rv->X[ir->rd] = pc + 4;
    LOOKUP_OR_UPDATE_BRANCH_HISTORY_TABLE();

#if RV32_HAS(SYSTEM)
    /*
     * relocate_enable_mmu is the first function called to set up the MMU.
     * Inside the function, at address 0x98, an invalid PTE is accessed,
     * causing a fetch page fault and trapping into the trap_handler, and
     * it will not return via sret.
     *
     * After the jalr instruction at physical address 0xc00000b4
     * (the final instruction of relocate_enable_mmu), the MMU becomes
     * available.
     *
     * Based on this, we need to manually escape from the trap_handler after
     * the jalr instruction is executed.
     */
    if (!reloc_enable_mmu && reloc_enable_mmu_jalr_addr == 0xc00000b4) {
        reloc_enable_mmu = true;
        need_retranslate = true;
        rv->trap_cnt = 0;
    }

#endif /* RV32_HAS(SYSTEM) */

    goto end_op;
})

/* clang-format off */
#define BRANCH_COND(type, x, y, cond) \
    (type) x cond (type) y
/* clang-format on */

#define BRANCH_FUNC(type, cond)                                             \
    IIF(RV32_HAS(EXT_C))(, const uint32_t pc = PC;);                        \
    if (BRANCH_COND(type, rv->X[ir->rs1], rv->X[ir->rs2], cond)) {          \
        IIF(RV32_HAS(SYSTEM))(                                              \
            {                                                               \
                if (!rv->trap_cnt) {                                        \
                    is_branch_taken = false;                                \
                }                                                           \
            },                                                              \
            is_branch_taken = false;);                                      \
        struct rv_insn *untaken = ir->branch_untaken;                       \
        if (!untaken)                                                       \
            goto nextop;                                                    \
        IIF(RV32_HAS(JIT))(RVOP_PROBE_TARGET(untaken, PC + 4, nextop);, );  \
        PC += 4;                                                            \
        IIF(RV32_HAS(SYSTEM))(                                              \
            if (!rv->trap_cnt) RVOP_CHAIN_TAIL(rv, untaken, cycle, PC);, ); \
        RVOP_NATIVE_BRANCH_TAIL(rv, untaken, cycle, PC);                    \
        goto end_op;                                                        \
    }                                                                       \
    IIF(RV32_HAS(SYSTEM))(                                                  \
        {                                                                   \
            if (!rv->trap_cnt) {                                            \
                is_branch_taken = true;                                     \
            }                                                               \
        },                                                                  \
        is_branch_taken = true;);                                           \
    PC += ir->imm;                                                          \
    /* check instruction misaligned */                                      \
    IIF(RV32_HAS(EXT_C))(, RV_EXC_BRANCH_MISALIGN(pc););                    \
    struct rv_insn *taken = ir->branch_taken;                               \
    if (taken) {                                                            \
        IIF(RV32_HAS(JIT))(RVOP_PROBE_TARGET(taken, PC, end_op);, );        \
        IIF(RV32_HAS(SYSTEM))(                                              \
            if (!rv->trap_cnt) RVOP_CHAIN_TAIL(rv, taken, cycle, PC);, );   \
        RVOP_NATIVE_BRANCH_TAIL(rv, taken, cycle, PC);                      \
    }                                                                       \
    goto end_op;

/* In RV32I and RV64I, if the branch is taken, set pc = pc + offset, where
 * offset is a multiple of two; else do nothing. The offset is 13 bits long.
 *
 * The condition for branch taken depends on the value in mnemonic, which is
 * one of:
 * - "beq": src1 == src2
 * - "bne": src1 != src2
 * - "blt": src1 < src2 as signed integers
 * - "bge": src1 >= src2 as signed integers
 * - "bltu": src1 < src2 as unsigned integers
 * - "bgeu": src1 >= src2 as unsigned integers
 *
 * On branch taken, an instruction-address-misaligned exception is generated
 * if the target pc is not 4-byte aligned.
 */

/* BEQ: Branch if Equal */
RVOP(beq, { BRANCH_FUNC(uint32_t, !=); })

/* BNE: Branch if Not Equal */
RVOP(bne, { BRANCH_FUNC(uint32_t, ==); })

/* BLT: Branch if Less Than */
RVOP(blt, { BRANCH_FUNC(int32_t, >=); })

/* BGE: Branch if Greater Than */
RVOP(bge, { BRANCH_FUNC(int32_t, <); })

/* BLTU: Branch if Less Than Unsigned */
RVOP(bltu, { BRANCH_FUNC(uint32_t, >=); })

/* BGEU: Branch if Greater Than Unsigned */
RVOP(bgeu, { BRANCH_FUNC(uint32_t, <); })

/* There are 5 types of loads: two for byte and halfword sizes, and one for word
 * size. Two instructions are required for byte and halfword loads because they
 * can be either zero-extended or sign-extended to fill the register. However,
 * for word-sized loads, an entire register's worth of data is read from memory,
 * and no extension is needed.
 */

/* RAM fast-path memory access macros
 *
 * In non-SYSTEM mode, bypass io callback indirection for direct RAM access.
 * This eliminates function pointer dispatch overhead per memory operation.
 * In SYSTEM mode, use io callbacks for MMU/TLB handling.
 *
 * USER_MEM_FN names the user-mode accessor for one operation: the inline
 * ram_* helper, or in a debug build the io callback, which the GDB data
 * watchpoints wrap to observe every access (see gdbstub.c).
 */
#if !RV32_HAS(SYSTEM)
#if RV32_HAS(GDBSTUB)
#define USER_MEM_FN(rv, op) (rv)->io.mem_##op
#else
#define USER_MEM_FN(rv, op) ram_##op
#endif
#define MEM_READ_W(rv, addr) USER_MEM_FN(rv, read_w)(rv, addr)
#define MEM_READ_S(rv, addr) USER_MEM_FN(rv, read_s)(rv, addr)
#define MEM_READ_B(rv, addr) USER_MEM_FN(rv, read_b)(rv, addr)
#define MEM_WRITE_W(rv, addr, val) USER_MEM_FN(rv, write_w)(rv, addr, val)
#define MEM_WRITE_S(rv, addr, val) USER_MEM_FN(rv, write_s)(rv, addr, val)
#define MEM_WRITE_B(rv, addr, val) USER_MEM_FN(rv, write_b)(rv, addr, val)
#else
/* A page fault runs the guest's trap handler inside the access. Store the
 * handler's running cycle count first, so that the trap handler counts on from
 * it, and continue from what that handler leaves: counters then include both
 * the instructions before the fault and those of the trap handler.
 */
#if RV32_HAS(JIT)
#define MEM_CODE_BEFORE() const uint64_t generation_ = jit_code_generation(rv)
#define MEM_CODE_AFTER()                            \
    do {                                            \
        if (generation_ != jit_code_generation(rv)) \
            rv->block_interrupted = true;           \
    } while (0)
#else
#define MEM_CODE_BEFORE() ((void) 0)
#define MEM_CODE_AFTER()                           \
    do {                                           \
        if (need_clear_block_map && !rv->trap_cnt) \
            rv->block_interrupted = true;          \
    } while (0)
#endif
#define MEM_READ_CYCLES(access)           \
    __extension__({                       \
        MEM_CODE_BEFORE();                \
        rv->csr_cycle = cycle;            \
        const uint32_t value_ = (access); \
        MEM_CODE_AFTER();                 \
        cycle = rv->csr_cycle;            \
        value_;                           \
    })
#define MEM_WRITE_CYCLES(access) \
    do {                         \
        MEM_CODE_BEFORE();       \
        rv->csr_cycle = cycle;   \
        (access);                \
        MEM_CODE_AFTER();        \
        cycle = rv->csr_cycle;   \
    } while (0)
#if RV32_HAS(JIT)
/* A tag hit cannot trap, so it also avoids publishing/reloading the running
 * cycle count around the MMU callback. Only the default MMU callbacks get
 * tags (jit_dtlb_fill), so replacement I/O remains observable.
 */
#define MEM_SYSTEM_TAG(addr_, type) \
    ((addr_) & (~(RV_PG_SIZE - 1) | (sizeof(type) - 1)))
#define MEM_SYSTEM_READ(rv, addr, type, fn)                                 \
    __extension__({                                                         \
        uint32_t addr_ = (addr);                                            \
        uint32_t idx_ = (addr_ >> RV_PG_SHIFT) & TLB_MASK;                  \
        type value_;                                                        \
        if ((MEM_SYSTEM_TAG(addr_, type) | mmu_ram_tag_context(rv)) ==      \
            (rv)->jit_dtlb[idx_].read_tag) {                                \
            memcpy(&value_, (void *) ((rv)->jit_dtlb[idx_].addend + addr_), \
                   sizeof(value_));                                         \
        } else {                                                            \
            value_ = MEM_READ_CYCLES((rv)->io.mem_##fn(rv, addr_));         \
        }                                                                   \
        value_;                                                             \
    })
#define MEM_SYSTEM_WRITE(rv, addr, val, type, fn)                           \
    do {                                                                    \
        uint32_t addr_ = (addr);                                            \
        uint32_t idx_ = (addr_ >> RV_PG_SHIFT) & TLB_MASK;                  \
        type value_ = (val);                                                \
        if ((MEM_SYSTEM_TAG(addr_, type) | mmu_ram_tag_context(rv)) ==      \
            (rv)->jit_dtlb[idx_].write_tag) {                               \
            memcpy((void *) ((rv)->jit_dtlb[idx_].addend + addr_), &value_, \
                   sizeof(value_));                                         \
        } else {                                                            \
            MEM_WRITE_CYCLES((rv)->io.mem_##fn(rv, addr_, value_));         \
        }                                                                   \
    } while (0)
#define MEM_READ_W(rv, addr) MEM_SYSTEM_READ(rv, addr, uint32_t, read_w)
#define MEM_READ_S(rv, addr) MEM_SYSTEM_READ(rv, addr, uint16_t, read_s)
#define MEM_READ_B(rv, addr) MEM_SYSTEM_READ(rv, addr, uint8_t, read_b)
#define MEM_WRITE_W(rv, addr, val) \
    MEM_SYSTEM_WRITE(rv, addr, val, uint32_t, write_w)
#define MEM_WRITE_S(rv, addr, val) \
    MEM_SYSTEM_WRITE(rv, addr, val, uint16_t, write_s)
#define MEM_WRITE_B(rv, addr, val) \
    MEM_SYSTEM_WRITE(rv, addr, val, uint8_t, write_b)
#else
#define MEM_READ_W(rv, addr) MEM_READ_CYCLES((rv)->io.mem_read_w(rv, addr))
#define MEM_READ_S(rv, addr) MEM_READ_CYCLES((rv)->io.mem_read_s(rv, addr))
#define MEM_READ_B(rv, addr) MEM_READ_CYCLES((rv)->io.mem_read_b(rv, addr))
#define MEM_WRITE_W(rv, addr, val) \
    MEM_WRITE_CYCLES((rv)->io.mem_write_w(rv, addr, val))
#define MEM_WRITE_S(rv, addr, val) \
    MEM_WRITE_CYCLES((rv)->io.mem_write_s(rv, addr, val))
#define MEM_WRITE_B(rv, addr, val) \
    MEM_WRITE_CYCLES((rv)->io.mem_write_b(rv, addr, val))
#endif
#endif

/* True when the access just performed raised a trap.
 *
 * In system mode a faulting translation does not unwind: it records the trap
 * and returns, and the RVOP wrapper only inspects the flag once the body has
 * run.  Anything in the body that must not happen on a fault has to ask.
 */
#if RV32_HAS(SYSTEM)
#define MEM_ACCESS_FAULTED() unlikely(need_handle_signal)
#else
#define MEM_ACCESS_FAULTED() false
#endif

/* Write a load's result only if the access completed: a faulting load leaves
 * its destination unchanged.
 */
#define MEM_LOAD(dst, read)              \
    do {                                 \
        const uint32_t loaded_ = (read); \
        if (!MEM_ACCESS_FAULTED())       \
            (dst) = loaded_;             \
    } while (0)

/* A fused integer load into x0 still performs its access, for the fault and
 * any side effect, but discards the result so that x0 stays zero. Unfused
 * loads into x0 run do_load_x0() instead.
 */
#define MEM_LOAD_X(rd, read)               \
    do {                                   \
        const uint32_t loaded_ = (read);   \
        if (!MEM_ACCESS_FAULTED() && (rd)) \
            rv->X[rd] = loaded_;           \
    } while (0)

/* A single-precision load NaN-boxes its result into the float register, and
 * only if the access completed.
 */
#define MEM_LOAD_F32(rd, read)           \
    do {                                 \
        const uint32_t loaded_ = (read); \
        if (!MEM_ACCESS_FAULTED())       \
            F32_SETV(rv, rd, loaded_);   \
    } while (0)

/* LB: Load Byte */
RVOP(lb, {
    uint32_t addr = rv->X[ir->rs1] + ir->imm;
    MEM_LOAD(rv->X[ir->rd], sign_extend_b(MEM_READ_B(rv, addr)));
})

/* LH: Load Halfword */
RVOP(lh, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(1, LOAD, false, 1);
    MEM_LOAD(rv->X[ir->rd], sign_extend_h(MEM_READ_S(rv, addr)));
})

/* LW: Load Word */
RVOP(lw, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, LOAD, false, 1);
    MEM_LOAD(rv->X[ir->rd], MEM_READ_W(rv, addr));
})

/* LBU: Load Byte Unsigned */
RVOP(lbu, {
    uint32_t addr = rv->X[ir->rs1] + ir->imm;
    MEM_LOAD(rv->X[ir->rd], MEM_READ_B(rv, addr));
})

/* LHU: Load Halfword Unsigned */
RVOP(lhu, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(1, LOAD, false, 1);
    MEM_LOAD(rv->X[ir->rd], MEM_READ_S(rv, addr));
})

/* There are 3 types of stores: byte, halfword, and word-sized. Unlike loads,
 * there are no signed or unsigned variants, as stores to memory write exactly
 * the number of bytes specified, and there is no sign or zero extension
 * involved.
 */

/* SB: Store Byte */
RVOP(sb, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    const uint32_t value = rv->X[ir->rs2];
    MEM_WRITE_B(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})

/* SH: Store Halfword */
RVOP(sh, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(1, STORE, false, 1);
    const uint32_t value = rv->X[ir->rs2];
    MEM_WRITE_S(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})

/* SW: Store Word */
RVOP(sw, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, STORE, false, 1);
    const uint32_t value = rv->X[ir->rs2];
    MEM_WRITE_W(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})

/* ADDI adds the sign-extended 12-bit immediate to register rs1. Arithmetic
 * overflow is ignored and the result is simply the low XLEN bits of the
 * result. ADDI rd, rs1, 0 is used to implement the MV rd, rs1 assembler
 * pseudo-instruction.
 */
RVOP(addi, { rv->X[ir->rd] = rv->X[ir->rs1] + ir->imm; })

/* SLTI place the value 1 in register rd if register rs1 is less than the
 * signextended immediate when both are treated as signed numbers, else 0 is
 * written to rd.
 */
RVOP(slti, { rv->X[ir->rd] = ((int32_t) (rv->X[ir->rs1]) < ir->imm) ? 1 : 0; })

/* SLTIU places the value 1 in register rd if register rs1 is less than the
 * immediate when both are treated as unsigned numbers, else 0 is written to rd.
 */
RVOP(sltiu, { rv->X[ir->rd] = (rv->X[ir->rs1] < (uint32_t) ir->imm) ? 1 : 0; })

/* XORI: Exclusive OR Immediate */
RVOP(xori, { rv->X[ir->rd] = rv->X[ir->rs1] ^ ir->imm; })

/* ORI: OR Immediate */
RVOP(ori, { rv->X[ir->rd] = rv->X[ir->rs1] | ir->imm; })

/* ANDI performs bitwise AND on register rs1 and the sign-extended 12-bit
 * immediate and place the result in rd.
 */
RVOP(andi, { rv->X[ir->rd] = rv->X[ir->rs1] & ir->imm; })

/* SLLI performs logical left shift on the value in register rs1 by the shift
 * amount held in the lower 5 bits of the immediate.
 */
RVOP(slli, { rv->X[ir->rd] = rv->X[ir->rs1] << (ir->imm & 0x1f); })

/* SRLI performs logical right shift on the value in register rs1 by the shift
 * amount held in the lower 5 bits of the immediate.
 */
RVOP(srli, { rv->X[ir->rd] = rv->X[ir->rs1] >> (ir->imm & 0x1f); })

/* SRAI performs arithmetic right shift on the value in register rs1 by the
 * shift amount held in the lower 5 bits of the immediate.
 */
RVOP(srai, { rv->X[ir->rd] = ((int32_t) rv->X[ir->rs1]) >> (ir->imm & 0x1f); })

/* ADD */
RVOP(add, { rv->X[ir->rd] = rv->X[ir->rs1] + rv->X[ir->rs2]; })

/* SUB: Subtract */
RVOP(sub, { rv->X[ir->rd] = rv->X[ir->rs1] - rv->X[ir->rs2]; })

/* SLL: Shift Left Logical */
RVOP(sll, { rv->X[ir->rd] = rv->X[ir->rs1] << (rv->X[ir->rs2] & 0x1f); })

/* SLT: Set on Less Than */
RVOP(slt, {
    rv->X[ir->rd] =
        ((int32_t) (rv->X[ir->rs1]) < (int32_t) (rv->X[ir->rs2])) ? 1 : 0;
})

/* SLTU: Set on Less Than Unsigned */
RVOP(sltu, { rv->X[ir->rd] = (rv->X[ir->rs1] < rv->X[ir->rs2]) ? 1 : 0; })

/* XOR: Exclusive OR */
RVOP(xor, {
  rv->X[ir->rd] = rv->X[ir->rs1] ^ rv->X[ir->rs2];
})

/* SRL: Shift Right Logical */
RVOP(srl, { rv->X[ir->rd] = rv->X[ir->rs1] >> (rv->X[ir->rs2] & 0x1f); })

/* SRA: Shift Right Arithmetic */
RVOP(sra,
     { rv->X[ir->rd] = ((int32_t) rv->X[ir->rs1]) >> (rv->X[ir->rs2] & 0x1f); })

/* OR */
RVOP(or, { rv->X[ir->rd] = rv->X[ir->rs1] | rv->X[ir->rs2]; })

/* AND */
/* clang-format off */
RVOP(
     and,
     { rv->X[ir->rd] = rv->X[ir->rs1] & rv->X[ir->rs2]; })
/* clang-format on */

/*
 * FENCE: order device I/O and memory accesses as viewed by other
 * RISC-V harts and external devices or coprocessors
 */
RVOP(fence, {
    PC += 4;
    /* FIXME: fill real implementations */
    goto end_op;
})

/* ECALL: Environment Call */
RVOP(ecall, {
    rv->compressed = false;
    rv->csr_cycle = cycle;
    rv->PC = PC;
    rv->io.on_ecall(rv);
    return true;
})

/* EBREAK: Environment Break */
RVOP(ebreak, {
    rv->compressed = false;
    rv->csr_cycle = cycle;
    rv->PC = PC;
    rv->io.on_ebreak(rv);
    return true;
})

/* WFI: Wait for Interrupt */
RVOP(wfi, {
    PC += 4;
#if RV32_HAS(SYSTEM_MMIO)
    /* Nothing can wake the hart before the next timer deadline or device
     * poll, so skip the idle cycles in between instead of spinning through
     * the guest's idle loop. The chain target is already the earlier of the
     * slice end and the timer's due cycle; the timer derives from the cycle
     * count, so guest time advances exactly as if the hart had waited. Wakeup
     * ignores the global enables, as WFI does. Devices that complete on host
     * threads, in host time, keep the idle loop: skipping would let the
     * guest's timeouts for them expire before they could complete.
     */
    if (rv->priv_mode != RV_PRIV_U_MODE && !(rv->csr_sip & rv->csr_sie) &&
        cycle < rv->branch_chain_cycle_target && !PRIV(rv)->host_paced)
        cycle = rv->branch_chain_cycle_target;
#endif
    goto end_op;
})

/* URET: return from traps in U-mode */
RVOP(uret, {
    /* FIXME: Implement */
    return false;
})

/* SRET: return from traps in S-mode */
#if RV32_HAS(SYSTEM)
RVOP(sret, {
    /* The return that enables interrupts again ends an interrupt the
     * dispatcher entered, wherever it resumes, since the handler may have
     * switched tasks. A trap taken inside the handler returns with them
     * still disabled.
     */
    if (rv->interrupt_entered && !rv->trap_cnt &&
        (!(rv->csr_sstatus & SSTATUS_SPP) ||
         (rv->csr_sstatus & SSTATUS_SPIE))) {
        rv->interrupt_grant = true;
        rv->interrupt_entered = false;
    }
    rv->priv_mode = (rv->csr_sstatus & SSTATUS_SPP) >> SSTATUS_SPP_SHIFT;
    /* Returning to U-mode leaves every trap level, since the kernel may have
     * switched tasks and not return to the outer handlers via sret. Otherwise,
     * leave only the innermost one and resume the outer handler.
     */
    if (rv->priv_mode == RV_PRIV_U_MODE)
        rv->trap_cnt = 0;
    else if (rv->trap_cnt)
        rv->trap_cnt--;
    rv->csr_sstatus &= ~(SSTATUS_SPP);

    const uint32_t sstatus_spie =
        (rv->csr_sstatus & SSTATUS_SPIE) >> SSTATUS_SPIE_SHIFT;
    /* SIE takes the saved SPIE, so clear it before restoring. */
    rv->csr_sstatus &= ~SSTATUS_SIE;
    rv->csr_sstatus |= (sstatus_spie << SSTATUS_SIE_SHIFT);
    rv->csr_sstatus |= SSTATUS_SPIE;

    rv->csr_mstatus &= ~MSTATUS_MPRV;
    mmu_access_context_changed(rv);
    rv->PC = rv->csr_sepc;

    return true;
})
#endif

/* HRET: return from traps in H-mode */
RVOP(hret, {
    /* FIXME: Implement */
    return false;
})

/* MRET: return from traps in M-mode */
RVOP(mret, {
    rv->priv_mode = (rv->csr_mstatus & MSTATUS_MPP) >> MSTATUS_MPP_SHIFT;
    rv->csr_mstatus &= ~(MSTATUS_MPP);

    const uint32_t mstatus_mpie =
        (rv->csr_mstatus & MSTATUS_MPIE) >> MSTATUS_MPIE_SHIFT;
    /* MIE takes the saved MPIE, so clear it before restoring. */
    rv->csr_mstatus &= ~MSTATUS_MIE;
    rv->csr_mstatus |= (mstatus_mpie << MSTATUS_MIE_SHIFT);
    rv->csr_mstatus |= MSTATUS_MPIE;

#if RV32_HAS(SYSTEM)
    if (rv->priv_mode != RV_PRIV_M_MODE)
        rv->csr_mstatus &= ~MSTATUS_MPRV;
    mmu_access_context_changed(rv);
#endif
    rv->PC = rv->csr_mepc;
    return true;
})

/* SFENCE.VMA: synchronize updates to in-memory memory-management data
 * structures with current execution.
 * This instruction invalidates TLB entries:
 * - rs1 = 0: all TLB entries (global flush)
 * - rs1 != 0: only the entry for virtual address in rs1
 * The rs2 field specifies ASID (not implemented, treated as global).
 *
 * For JIT mode, we also invalidate compiled blocks that may contain stale
 * VA→PA mappings. This is necessary when PTEs are modified without changing
 * SATP (e.g., munmap + mmap to different PA, or mprotect changes).
 */
RVOP(sfencevma, {
    /* The reservation records a virtual address, so a mapping change could
     * otherwise leave it pointing at a different physical word.
     */
    RV_RESERVE_CLEAR(rv);
#if RV32_HAS(SYSTEM)
    if (ir->rs1 == 0) {
        T1C_COUNT(sfence_all, 1);
        /* Global flush: invalidate all TLB entries */
        mmu_tlb_flush_all(rv);
#if RV32_HAS(JIT)
        retire_stale_code(rv);
#endif
    } else {
        T1C_COUNT(sfence_page, 1);
        /* Selective flush: invalidate TLB entry for specific VA */
        uint32_t va = rv->X[ir->rs1];
        mmu_tlb_flush(rv, va);
#if RV32_HAS(JIT)
        /* Linux flushes data pages far more often than code, so first check
         * whether the page holds any block or translated code.
         */
        const uint32_t previous_page = (va & ~(RV_PG_SIZE - 1)) - RV_PG_SIZE;
        /* A C-enabled block starting at the previous page's last halfword
         * can depend on this page for its upper instruction half.
         * Conservatively retire when either indexed start page holds code,
         * across all tiers.
         */
        /* Artifact bindings need no decoded block, but their pages are
         * recorded, and checking one page's records is cheap.
         */
        const bool has_code =
            IIF(RV32_HAS(T2C))(rv->aot_index ||, )
                jit_page_has_code_any(rv->jit_state, va) ||
            mmu_code_superpage(rv, va) ||
            cache_has_va_any(rv->block_cache, va) ||
            (RV32_HAS(EXT_C) &&
             (jit_page_has_code_any(rv->jit_state, previous_page) ||
              cache_has_va_any(rv->block_cache, previous_page)));
        if (has_code)
            retire_stale_page(rv, va);
#endif
    }
#endif
#if RV32_HAS(SYSTEM) && !RV32_HAS(JIT)
    /* Cached instructions and their links may still name the old mapping.
     * Retire them through the normal deferred clear, after the instruction
     * handler (and any enclosing synchronous trap) has finished using its IR.
     * Linux flushes single data pages far more often than code, so a
     * selective flush clears only when its page may hold a block.
     */
    if (!ir->rs1 || mmu_may_hold_code(rv, rv->X[ir->rs1]))
        need_clear_block_map = true;
    goto nextop;
#else
    PC += 4;
    goto end_op;
#endif
})

#if RV32_HAS(Zifencei) /* RV32 Zifencei Standard Extension */
/* FENCE.I: Instruction fence for self-modifying code synchronization.
 * Ensures that stores to instruction memory are visible to instruction fetches.
 * Must invalidate all cached/JITed code since instruction stream may have
 * changed.
 *
 * Unlike SFENCE.VMA which handles virtual memory changes, FENCE.I handles
 * instruction cache coherence - required when code modifies itself or loads
 * new code (e.g., dynamic linkers, JIT compilers running inside the guest).
 */
RVOP(fencei, {
    T1C_COUNT(fence_i, 1);
    PC += 4;
#if RV32_HAS(JIT) && RV32_HAS(SYSTEM)
    /* FENCE.I is a global instruction cache barrier: any page of any address
     * space may hold new instructions. Linux issues it for every program it
     * starts, though, and its own text never changes: unless a write reached
     * a page of shared kernel code (see mmu_note_store()), retire every other
     * address space and keep the kernel's decoded, compiled and bound code.
     * AOT collection still flushes: decoding the kernel's pages again yields
     * page graphs that make process creation 3% faster on replay.
     */
    const bool keep_shared UNUSED =
        !ATOMIC_LOAD(&rv->shared_code_written, ATOMIC_ACQUIRE) &&
        !IIF(RV32_HAS(T2C))(PRIV(rv)->aot_collect, false);
#else
    const bool keep_shared UNUSED = false;
#endif
#if RV32_HAS(T2C)
    if (aot_enabled(rv)) {
        rv->aot_fences++;
        t2c_aot_invalidate(rv, keep_shared);
    }
#endif
#if RV32_HAS(JIT) && RV32_HAS(SYSTEM)
    uint32_t n_invalidated UNUSED;
    if (keep_shared) {
        n_invalidated = cache_invalidate_unshared(rv->block_cache);
        jit_retire_unshared(rv->jit_state);
    } else {
        n_invalidated = cache_invalidate_all(rv->block_cache);
        jit_flush(rv);
        mmu_forget_shared_code(rv);
    }
    T1C_COUNT(fence_i_blocks, n_invalidated);
#endif
#if RV32_HAS(JIT) && !RV32_HAS(SYSTEM)
    /* The active interpreter handler still owns its decoded instruction. End
     * the step instead: the next rv_step retires every block on entry, so no
     * dispatch pays for a check.
     */
    rv->user_fence_pending = true;
#endif
#if !RV32_HAS(JIT)
    /* The active handler still owns its IR. Let the dispatcher retire it
     * before fetching another block, after any synchronous trap unwinds.
     */
    need_clear_block_map = true;
#endif
    rv->csr_cycle = cycle;
    rv->PC = PC;
    return !(RV32_HAS(JIT) && !RV32_HAS(SYSTEM));
})
#endif

#if RV32_HAS(Zicsr) /* RV32 Zicsr Standard Extension */
/* CSRRW: Atomic Read/Write CSR */
RVOP(csrrw, {
    uint32_t tmp = csr_csrrw(rv, ir->imm, rv->X[ir->rs1], cycle);
    rv->X[ir->rd] = ir->rd ? tmp : rv->X[ir->rd];
})

/* CSRRS: Atomic Read and Set Bits in CSR */
/* The initial value in integer register rs1 is treated as a bit mask that
 * specifies the bit positions to be set in the CSR. Any bit that is set in
 * rs1 will result in the corresponding bit being set in the CSR, provided
 * that the CSR bit is writable. Other bits in the CSR remain unaffected,
 * although some CSRs might exhibit side effects when written to.
 *
 * See Page 56 of the RISC-V Unprivileged Specification.
 */
RVOP(csrrs, {
    uint32_t tmp = csr_csrrs(
        rv, ir->imm, (ir->rs1 == rv_reg_zero) ? 0U : rv->X[ir->rs1], cycle);
    rv->X[ir->rd] = ir->rd ? tmp : rv->X[ir->rd];
})

/* CSRRC: Atomic Read and Clear Bits in CSR */
RVOP(csrrc, {
    uint32_t tmp = csr_csrrc(
        rv, ir->imm, (ir->rs1 == rv_reg_zero) ? 0U : rv->X[ir->rs1], cycle);
    rv->X[ir->rd] = ir->rd ? tmp : rv->X[ir->rd];
})

/* CSRRWI */
RVOP(csrrwi, {
    uint32_t tmp = csr_csrrw(rv, ir->imm, ir->rs1, cycle);
    rv->X[ir->rd] = ir->rd ? tmp : rv->X[ir->rd];
})

/* CSRRSI */
RVOP(csrrsi, {
    uint32_t tmp = csr_csrrs(rv, ir->imm, ir->rs1, cycle);
    rv->X[ir->rd] = ir->rd ? tmp : rv->X[ir->rd];
})

/* CSRRCI */
RVOP(csrrci, {
    uint32_t tmp = csr_csrrc(rv, ir->imm, ir->rs1, cycle);
    rv->X[ir->rd] = ir->rd ? tmp : rv->X[ir->rd];
})
#endif

/* RV32M Standard Extension */

#if RV32_HAS(EXT_M)
/* MUL: Multiply */
RVOP(mul, {
    const int64_t multiplicand = (int32_t) rv->X[ir->rs1];
    const int64_t multiplier = (int32_t) rv->X[ir->rs2];
    rv->X[ir->rd] =
        ((uint64_t) (multiplicand * multiplier)) & ((1ULL << 32) - 1);
})

/* MULH: Multiply High Signed Signed */
/* It is important to first cast rs1 and rs2 to i32 so that the subsequent
 * cast to i64 sign-extends the register values.
 */
RVOP(mulh, {
    const int64_t multiplicand = (int32_t) rv->X[ir->rs1];
    const int64_t multiplier = (int32_t) rv->X[ir->rs2];
    rv->X[ir->rd] = ((uint64_t) (multiplicand * multiplier)) >> 32;
})

/* MULHSU: Multiply High Signed Unsigned */
/* It is essential to perform an initial cast of rs1 to i32, ensuring that the
 * subsequent cast to i64 results in sign extension of the register value.
 * Additionally, rs2 should not undergo sign extension.
 */
RVOP(mulhsu, {
    const int64_t multiplicand = (int32_t) rv->X[ir->rs1];
    const uint64_t umultiplier = rv->X[ir->rs2];
    rv->X[ir->rd] = ((uint64_t) (multiplicand * umultiplier)) >> 32;
})

/* MULHU: Multiply High Unsigned Unsigned */
RVOP(mulhu, {
    rv->X[ir->rd] =
        ((uint64_t) rv->X[ir->rs1] * (uint64_t) rv->X[ir->rs2]) >> 32;
})

/* DIV: Divide Signed */
/* +------------------------+-----------+----------+-----------+
 * |       Condition        |  Dividend |  Divisor |   DIV[W]  |
 * +------------------------+-----------+----------+-----------+
 * | Division by zero       |  x        |  0       |  −1       |
 * | Overflow (signed only) |  −2^{L−1} |  −1      |  −2^{L−1} |
 * +------------------------+-----------+----------+-----------+
 */
RVOP(div, { rv->X[ir->rd] = rv_div((int32_t) rv->X[ir->rs1], rv->X[ir->rs2]); })

/* DIVU: Divide Unsigned */
/* +------------------------+-----------+----------+----------+
 * |       Condition        |  Dividend |  Divisor |  DIVU[W] |
 * +------------------------+-----------+----------+----------+
 * | Division by zero       |  x        |  0       |  2^L − 1 |
 * +------------------------+-----------+----------+----------+
 */
RVOP(divu, {
    const uint32_t udividend = rv->X[ir->rs1];
    const uint32_t udivisor = rv->X[ir->rs2];
    rv->X[ir->rd] = !udivisor ? ~0U : udividend / udivisor;
})

/* clang-format off */
/* REM: Remainder Signed */
/* +------------------------+-----------+----------+---------+
 * |       Condition        |  Dividend |  Divisor |  REM[W] |
 * +------------------------+-----------+----------+---------+
 * | Division by zero       |  x        |  0       |  x      |
 * | Overflow (signed only) |  −2^{L−1} |  −1      |  0      |
 * +------------------------+-----------+----------+---------+
 */
RVOP(rem, {
    rv->X[ir->rd] = rv_rem((int32_t) rv->X[ir->rs1], rv->X[ir->rs2]);
})

/* REMU: Remainder Unsigned */
/* +------------------------+-----------+----------+----------+
 * |       Condition        |  Dividend |  Divisor |  REMU[W] |
 * +------------------------+-----------+----------+----------+
 * | Division by zero       |  x        |  0       |  x       |
 * +------------------------+-----------+----------+----------+
 */
RVOP(remu, {
    const uint32_t udividend = rv->X[ir->rs1];
    const uint32_t udivisor = rv->X[ir->rs2];
    rv->X[ir->rd] = !udivisor ? udividend : udividend
    % udivisor;
})
/* clang-format on */
#endif

/* RV32A Standard Extension */

#if RV32_HAS(EXT_A)
/* The Atomic Memory Operation (AMO) instructions execute read-modify-write
 * operations to synchronize multiple processors and are encoded in an R-type
 * instruction format.
 *
 * These AMO instructions guarantee atomicity when loading a data value from
 * the memory address stored in the register rs1. The loaded value is then
 * transferred to the register rd, where a binary operator is applied to this
 * value and the original value stored in the register rs2. Finally, the
 * resulting value is stored back to the memory address in rs1, ensuring
 * atomicity.
 *
 * AMOs support the manipulation of 64-bit words exclusively in RV64, whereas
 * both 64-bit and 32-bit words can be manipulated in other systems. In RV64,
 * when performing 32-bit AMOs, the value placed in the register rd is always
 * sign-extended.
 *
 * At present, AMO is not implemented atomically because the emulated RISC-V
 * core just runs on single thread, and no out-of-order execution happens.
 * In addition, rl/aq are not handled.
 */

/* LR.W: Load Reserved */
RVOP(lrw, {
    const uint32_t addr = rv->X[ir->rs1];
    RV_EXC_ALIGNED_ONLY_HANDLER(3, LOAD);
    /* The load is performed even when rd is x0, because it still faults on
     * an inaccessible address and still has the side effects of an MMIO
     * read; only writing the result back is conditional.
     */
    const uint32_t value = MEM_READ_W(rv, addr);
    /* Nothing is committed when the access faulted.  The trap has already
     * been taken and the instruction will be retried from sepc, so writing
     * the fault's placeholder into rd would corrupt the retry whenever rd
     * and rs1 are the same register, and re-arming the reservation would
     * undo the clearing the trap just did.
     */
    if (!MEM_ACCESS_FAULTED()) {
        if (ir->rd)
            rv->X[ir->rd] = value;
        RV_RESERVE_SET(rv, addr);
    }
})

/* SC.W: Store Conditional */
RVOP(scw, {
    const uint32_t addr = rv->X[ir->rs1];
    RV_EXC_ALIGNED_ONLY_HANDLER(3, STORE);
    /* A reservation is consumed whether or not it matches, so that a
     * failing SC.W cannot be retried against a stale one.
     */
    const bool reserved = RV_RESERVE_MATCHES(rv, addr);
    RV_RESERVE_CLEAR(rv);
    if (!reserved) {
        /* Nonzero means failure, and the store does not happen.  rd is
         * checked because x0 must stay zero.
         */
        if (ir->rd)
            rv->X[ir->rd] = 1;
    } else {
        const uint32_t value = rv->X[ir->rs2];
        MEM_WRITE_W(rv, addr, value);
        /* A faulting store reports nothing: the trap is taken and the
         * instruction is retried, so rd must not be told it succeeded.
         */
        if (!MEM_ACCESS_FAULTED()) {
            if (ir->rd)
                rv->X[ir->rd] = 0;
#if RV32_HAS(ARCH_TEST)
            check_tohost_write(rv, addr, value);
#endif
        }
    }
})

/* An AMO reads, combines, and writes one word. It commits nothing unless both
 * accesses complete: a faulting write, such as one to a copy-on-write page,
 * retries the instruction, which must still see its original rd and rs2.
 * In system mode, translate for writing first: any page fault an AMO takes is
 * a store/AMO page fault, never the load fault its read would raise.
 */
#if RV32_HAS(SYSTEM)
#define AMO_WRITE_FAULTED(addr)                                 \
    ((void) MEM_READ_CYCLES(rv->io.mem_translate(rv, addr, W)), \
     MEM_ACCESS_FAULTED())
#else
#define AMO_WRITE_FAULTED(addr) false
#endif
#define AMO_OP(res_expr)                                                       \
    const uint32_t addr = rv->X[ir->rs1];                                      \
    RV_EXC_ALIGNED_ONLY_HANDLER(3, STORE);                                     \
    if (!AMO_WRITE_FAULTED(addr)) {                                            \
        const uint32_t value1 = MEM_READ_W(rv, addr);                          \
        if (!MEM_ACCESS_FAULTED()) {                                           \
            const uint32_t value2 = rv->X[ir->rs2];                            \
            const uint32_t res = (res_expr);                                   \
            MEM_WRITE_W(rv, addr, res);                                        \
            if (!MEM_ACCESS_FAULTED()) {                                       \
                if (ir->rd)                                                    \
                    rv->X[ir->rd] = value1;                                    \
                IIF(RV32_HAS(ARCH_TEST))(check_tohost_write(rv, addr, res);, ) \
            }                                                                  \
        }                                                                      \
    }

/* AMOSWAP.W: Atomic Swap */
RVOP(amoswapw, { AMO_OP(value2); })

/* AMOADD.W: Atomic ADD */
RVOP(amoaddw, { AMO_OP(value1 + value2); })

/* AMOXOR.W: Atomic XOR */
RVOP(amoxorw, { AMO_OP(value1 ^ value2); })

/* AMOAND.W: Atomic AND */
RVOP(amoandw, { AMO_OP(value1 & value2); })

/* AMOOR.W: Atomic OR */
RVOP(amoorw, { AMO_OP(value1 | value2); })

/* AMOMIN.W: Atomic MIN */
RVOP(amominw,
     { AMO_OP((int32_t) value1 < (int32_t) value2 ? value1 : value2); })

/* AMOMAX.W: Atomic MAX */
RVOP(amomaxw,
     { AMO_OP((int32_t) value1 > (int32_t) value2 ? value1 : value2); })

/* AMOMINU.W */
RVOP(amominuw, { AMO_OP(value1 < value2 ? value1 : value2); })

/* AMOMAXU.W */
RVOP(amomaxuw, { AMO_OP(value1 > value2 ? value1 : value2); })
#undef AMO_OP
#undef AMO_WRITE_FAULTED
#endif /* RV32_HAS(EXT_A) */

/* RV32F Standard Extension */

#if RV32_HAS(EXT_F)
/* FLW */
RVOP(flw, {
    /* copy into the float register */
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, LOAD, false, 1);
    MEM_LOAD_F32(ir->rd, MEM_READ_W(rv, addr));
})

/* FSW */
RVOP(fsw, {
    /* copy from float registers */
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, STORE, false, 1);
    const uint32_t value = rv->F[ir->rs2].v;
    MEM_WRITE_W(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})

/* FMADD.S */
RVOP(fmadds, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd,
            f32_mulAdd(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2),
                       F32_SRC(rv, ir->rs3)));
    set_fflag(rv);
})

/* FMSUB.S */
RVOP(fmsubs, {
    RV_SET_ROUNDING_MODE(ir->rm);
    riscv_float_t tmp = F32_SRC(rv, ir->rs3);
    tmp.v ^= FMASK_SIGN;
    F32_SET(rv, ir->rd,
            f32_mulAdd(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2), tmp));
    set_fflag(rv);
})

/* FNMSUB.S */
RVOP(fnmsubs, {
    RV_SET_ROUNDING_MODE(ir->rm);
    riscv_float_t tmp = F32_SRC(rv, ir->rs1);
    tmp.v ^= FMASK_SIGN;
    F32_SET(rv, ir->rd,
            f32_mulAdd(tmp, F32_SRC(rv, ir->rs2), F32_SRC(rv, ir->rs3)));
    set_fflag(rv);
})

/* FNMADD.S */
RVOP(fnmadds, {
    RV_SET_ROUNDING_MODE(ir->rm);
    riscv_float_t tmp1 = F32_SRC(rv, ir->rs1);
    riscv_float_t tmp2 = F32_SRC(rv, ir->rs3);
    tmp1.v ^= FMASK_SIGN;
    tmp2.v ^= FMASK_SIGN;
    F32_SET(rv, ir->rd, f32_mulAdd(tmp1, F32_SRC(rv, ir->rs2), tmp2));
    set_fflag(rv);
})

/* FADD.S */
RVOP(fadds, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, f32_add(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)));
    set_fflag(rv);
})

/* FSUB.S */
RVOP(fsubs, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, f32_sub(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)));
    set_fflag(rv);
})

/* FMUL.S */
RVOP(fmuls, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, f32_mul(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)));
    set_fflag(rv);
})

/* FDIV.S */
RVOP(fdivs, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, f32_div(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)));
    set_fflag(rv);
})

/* FSQRT.S */
RVOP(fsqrts, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, f32_sqrt(F32_SRC(rv, ir->rs1)));
    set_fflag(rv);
})

/* FSGNJ.S */
RVOP(fsgnjs, {
    F32_SETV(rv, ir->rd,
             (F32_SRC(rv, ir->rs1).v & ~FMASK_SIGN) |
                 (F32_SRC(rv, ir->rs2).v & FMASK_SIGN));
})

/* FSGNJN.S */
RVOP(fsgnjns, {
    F32_SETV(rv, ir->rd,
             (F32_SRC(rv, ir->rs1).v & ~FMASK_SIGN) |
                 (~F32_SRC(rv, ir->rs2).v & FMASK_SIGN));
})

/* FSGNJX.S */
RVOP(fsgnjxs, {
    F32_SETV(rv, ir->rd,
             F32_SRC(rv, ir->rs1).v ^ (F32_SRC(rv, ir->rs2).v & FMASK_SIGN));
})

/* FMIN.S
 * In IEEE754-201x, fmin(x, y) return
 * - min(x,y) if both numbers are not NaN
 * - if one is NaN and another is a number, return the number
 * - if both are NaN, return NaN
 * When input is signaling NaN, raise invalid operation
 */
RVOP(fmins, {
    if (f32_isSignalingNaN(F32_SRC(rv, ir->rs1)) ||
        f32_isSignalingNaN(F32_SRC(rv, ir->rs2)))
        rv->csr_fcsr |= FFLAG_INVALID_OP;
    bool less = f32_lt_quiet(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)) ||
                (f32_eq(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)) &&
                 (F32_SRC(rv, ir->rs1).v & FMASK_SIGN));
    if (is_nan(F32_SRC(rv, ir->rs1).v) && is_nan(F32_SRC(rv, ir->rs2).v))
        F32_SETV(rv, ir->rd, RV_NAN);
    else
        F32_SET(
            rv, ir->rd,
            (less || is_nan(F32_SRC(rv, ir->rs2).v)
                 ? F32_SRC(rv, ir->rs1)
                 : F32_SRC(rv, ir->rs2))); /* The comparisons above raise
                                            * SoftFloat flags for a signaling
                                            * NaN; take them now so they do not
                                            * surface in a later instruction.
                                            */
    set_fflag(rv);
})

/* FMAX.S */
RVOP(fmaxs, {
    if (f32_isSignalingNaN(F32_SRC(rv, ir->rs1)) ||
        f32_isSignalingNaN(F32_SRC(rv, ir->rs2)))
        rv->csr_fcsr |= FFLAG_INVALID_OP;
    bool greater = f32_lt_quiet(F32_SRC(rv, ir->rs2), F32_SRC(rv, ir->rs1)) ||
                   (f32_eq(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2)) &&
                    (F32_SRC(rv, ir->rs2).v & FMASK_SIGN));
    if (is_nan(F32_SRC(rv, ir->rs1).v) && is_nan(F32_SRC(rv, ir->rs2).v))
        F32_SETV(rv, ir->rd, RV_NAN);
    else
        F32_SET(
            rv, ir->rd,
            (greater || is_nan(F32_SRC(rv, ir->rs2).v)
                 ? F32_SRC(rv, ir->rs1)
                 : F32_SRC(rv, ir->rs2))); /* The comparisons above raise
                                            * SoftFloat flags for a signaling
                                            * NaN; take them now so they do not
                                            * surface in a later instruction.
                                            */
    set_fflag(rv);
})

/* FCVT.W.S and FCVT.WU.S convert a floating point number to an integer,
 * the rounding mode is specified in rm field.
 */

/* FCVT.W.S */
RVOP(fcvtws, {
    RV_SET_ROUNDING_MODE(ir->rm);
    uint32_t ret =
        f32_to_i32(F32_SRC(rv, ir->rs1), softfloat_roundingMode, true);
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

/* FCVT.WU.S */
RVOP(fcvtwus, {
    RV_SET_ROUNDING_MODE(ir->rm);
    uint32_t ret =
        f32_to_ui32(F32_SRC(rv, ir->rs1), softfloat_roundingMode, true);
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

/* FMV.X.W */
RVOP(fmvxw, {
    if (ir->rd)
        rv->X[ir->rd] = rv->F[ir->rs1].v;
})

/* FEQ.S performs a quiet comparison: it only sets the invalid operation
 * exception flag if either input is a signaling NaN.
 */
RVOP(feqs, {
    uint32_t ret = f32_eq(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2));
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

/* FLT.S and FLE.S perform what the IEEE 754-2008 standard refers to as
 * signaling comparisons: that is, they set the invalid operation exception
 * flag if either input is NaN.
 */
RVOP(flts, {
    uint32_t ret = f32_lt(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2));
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

RVOP(fles, {
    uint32_t ret = f32_le(F32_SRC(rv, ir->rs1), F32_SRC(rv, ir->rs2));
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

/* FCLASS.S */
RVOP(fclasss, {
    if (ir->rd)
        rv->X[ir->rd] = calc_fclass(F32_SRC(rv, ir->rs1).v);
})

/* FCVT.S.W */
RVOP(fcvtsw, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, i32_to_f32(rv->X[ir->rs1]));
    set_fflag(rv);
})

/* FCVT.S.WU */
RVOP(fcvtswu, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, ui32_to_f32(rv->X[ir->rs1]));
    set_fflag(rv);
})

/* FMV.W.X */
RVOP(fmvwx, { F32_SETV(rv, ir->rd, rv->X[ir->rs1]); })
#endif

/* RV32D Standard Extension */

#if RV32_HAS(EXT_D)
/* FLD */
RVOP(fld, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(7, LOAD, false, 1);
    const uint32_t lo = MEM_READ_W(rv, addr);
    const uint32_t hi = MEM_ACCESS_FAULTED() ? 0 : MEM_READ_W(rv, addr + 4);
    if (!MEM_ACCESS_FAULTED()) {
        rv->F[ir->rd].v = lo;
        rv->F_hi[ir->rd] = hi;
    }
})

/* FSD */
RVOP(fsd, {
    const uint32_t addr = rv->X[ir->rs1] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(7, STORE, false, 1);
    MEM_WRITE_W(rv, addr, rv->F[ir->rs2].v);
    if (!MEM_ACCESS_FAULTED())
        MEM_WRITE_W(rv, addr + 4, rv->F_hi[ir->rs2]);
})

/* The arithmetic forms mirror the single-precision ones on 64-bit values. */
#define D_ARITH(name, expr)                                 \
    RVOP(name, {                                            \
        RV_SET_ROUNDING_MODE(ir->rm);                       \
        const softfloat_float64_t a = f64_reg(rv, ir->rs1); \
        const softfloat_float64_t b = f64_reg(rv, ir->rs2); \
        (void) a;                                           \
        (void) b;                                           \
        f64_set(rv, ir->rd, (expr));                        \
        set_fflag(rv);                                      \
    })

D_ARITH(faddd, f64_add(a, b))
D_ARITH(fsubd, f64_sub(a, b))
D_ARITH(fmuld, f64_mul(a, b))
D_ARITH(fdivd, f64_div(a, b))
#undef D_ARITH

/* The fused forms take a third register. */
#define D_FUSED(name, neg_product, neg_addend)              \
    RVOP(name, {                                            \
        RV_SET_ROUNDING_MODE(ir->rm);                       \
        softfloat_float64_t a = f64_reg(rv, ir->rs1);       \
        const softfloat_float64_t b = f64_reg(rv, ir->rs2); \
        softfloat_float64_t c = f64_reg(rv, ir->rs3);       \
        if (neg_product)                                    \
            a.v ^= FMASK64_SIGN;                            \
        if (neg_addend)                                     \
            c.v ^= FMASK64_SIGN;                            \
        f64_set(rv, ir->rd, f64_mulAdd(a, b, c));           \
        set_fflag(rv);                                      \
    })

D_FUSED(fmaddd, false, false)
D_FUSED(fmsubd, false, true)
D_FUSED(fnmsubd, true, false)
D_FUSED(fnmaddd, true, true)
#undef D_FUSED

/* FSQRT.D */
RVOP(fsqrtd, {
    RV_SET_ROUNDING_MODE(ir->rm);
    f64_set(rv, ir->rd, f64_sqrt(f64_reg(rv, ir->rs1)));
    set_fflag(rv);
})

/* FSGNJ.D, FSGNJN.D, FSGNJX.D */
#define D_SGNJ(name, expr)                         \
    RVOP(name, {                                   \
        const uint64_t a = f64_reg(rv, ir->rs1).v; \
        const uint64_t b = f64_reg(rv, ir->rs2).v; \
        softfloat_float64_t out;                   \
        out.v = (expr);                            \
        f64_set(rv, ir->rd, out);                  \
    })
D_SGNJ(fsgnjd, (a & ~FMASK64_SIGN) | (b & FMASK64_SIGN))
D_SGNJ(fsgnjnd, (a & ~FMASK64_SIGN) | (~b & FMASK64_SIGN))
D_SGNJ(fsgnjxd, a ^ (b & FMASK64_SIGN))
#undef D_SGNJ

/* FMIN.D and FMAX.D follow FMIN.S and FMAX.S: a NaN loses to a number, two
 * NaNs give the canonical NaN, and a signaling NaN raises invalid operation.
 */
#define D_MINMAX(name, pick_first)                          \
    RVOP(name, {                                            \
        const softfloat_float64_t a = f64_reg(rv, ir->rs1); \
        const softfloat_float64_t b = f64_reg(rv, ir->rs2); \
        softfloat_float64_t out;                            \
        if (f64_isSignalingNaN(a) || f64_isSignalingNaN(b)) \
            rv->csr_fcsr |= FFLAG_INVALID_OP;               \
        if (is_nan64(a.v) && is_nan64(b.v))                 \
            out.v = RV_NAN64;                               \
        else if (is_nan64(a.v))                             \
            out = b;                                        \
        else if (is_nan64(b.v))                             \
            out = a;                                        \
        else                                                \
            out = (pick_first) ? a : b;                     \
        f64_set(rv, ir->rd, out);                           \
        set_fflag(rv);                                      \
    })
D_MINMAX(fmind, f64_lt_quiet(a, b) || (f64_eq(a, b) && (a.v & FMASK64_SIGN)))
D_MINMAX(fmaxd, f64_lt_quiet(b, a) || (f64_eq(a, b) && (b.v & FMASK64_SIGN)))
#undef D_MINMAX

/* FCVT.S.D */
RVOP(fcvtsd, {
    RV_SET_ROUNDING_MODE(ir->rm);
    F32_SET(rv, ir->rd, f64_to_f32(f64_reg(rv, ir->rs1)));
    set_fflag(rv);
})

/* FCVT.D.S */
RVOP(fcvtds, {
    RV_SET_ROUNDING_MODE(ir->rm);
    f64_set(rv, ir->rd, f32_to_f64(F32_SRC(rv, ir->rs1)));
    set_fflag(rv);
})

/* FEQ.D is a quiet comparison; FLT.D and FLE.D are signaling ones. */
RVOP(feqd, {
    uint32_t ret = f64_eq(f64_reg(rv, ir->rs1), f64_reg(rv, ir->rs2));
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

RVOP(fltd, {
    uint32_t ret = f64_lt(f64_reg(rv, ir->rs1), f64_reg(rv, ir->rs2));
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

RVOP(fled, {
    uint32_t ret = f64_le(f64_reg(rv, ir->rs1), f64_reg(rv, ir->rs2));
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

/* FCLASS.D */
RVOP(fclassd, {
    if (ir->rd)
        rv->X[ir->rd] = calc_fclass64(f64_reg(rv, ir->rs1).v);
})

/* FCVT.W.D and FCVT.WU.D */
RVOP(fcvtwd, {
    RV_SET_ROUNDING_MODE(ir->rm);
    uint32_t ret =
        f64_to_i32(f64_reg(rv, ir->rs1), softfloat_roundingMode, true);
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

RVOP(fcvtwud, {
    RV_SET_ROUNDING_MODE(ir->rm);
    uint32_t ret =
        f64_to_ui32(f64_reg(rv, ir->rs1), softfloat_roundingMode, true);
    if (ir->rd)
        rv->X[ir->rd] = ret;
    set_fflag(rv);
})

/* FCVT.D.W and FCVT.D.WU: every 32-bit integer is exact in a double, but F
 * still requires rm to be decoded as usual, so a reserved rm traps here too.
 */
RVOP(fcvtdw, {
    RV_SET_ROUNDING_MODE(ir->rm);
    f64_set(rv, ir->rd, i32_to_f64((int32_t) rv->X[ir->rs1]));
    set_fflag(rv);
})

RVOP(fcvtdwu, {
    RV_SET_ROUNDING_MODE(ir->rm);
    f64_set(rv, ir->rd, ui32_to_f64(rv->X[ir->rs1]));
    set_fflag(rv);
})
#endif

/* RV32C Standard Extension */

#if RV32_HAS(EXT_C)
/* C.ADDI4SPN is a CIW-format instruction that adds a zero-extended non-zero
 * immediate, scaledby 4, to the stack pointer, x2, and writes the result to
 * rd'.
 * This instruction is used to generate pointers to stack-allocated variables,
 * and expands to addi rd', x2, nzuimm[9:2].
 */
RVOP(caddi4spn, { rv->X[ir->rd] = rv->X[rv_reg_sp] + (uint16_t) ir->imm; })

/* C.LW loads a 32-bit value from memory into register rd'. It computes an
 * effective address by adding the zero-extended offset, scaled by 4, to the
 * base address in register rs1'. It expands to lw rd', offset[6:2](rs1').
 */
RVOP(clw, {
    const uint32_t addr = rv->X[ir->rs1] + (uint32_t) ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, LOAD, true, 1);
    MEM_LOAD(rv->X[ir->rd], MEM_READ_W(rv, addr));
})

/* C.SW stores a 32-bit value in register rs2' to memory. It computes an
 * effective address by adding the zero-extended offset, scaled by 4, to the
 * base address in register rs1'.
 * It expands to sw rs2', offset[6:2](rs1').
 */
RVOP(csw, {
    const uint32_t addr = rv->X[ir->rs1] + (uint32_t) ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, STORE, true, 1);
    const uint32_t value = rv->X[ir->rs2];
    MEM_WRITE_W(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})

/* C.NOP */
RVOP(cnop, {/* no operation */})

/* C.ADDI adds the non-zero sign-extended 6-bit immediate to the value in
 * register rd then writes the result to rd. C.ADDI expands into
 * addi rd, rd, nzimm[5:0]. C.ADDI is only valid when rd'=x0. The code point
 * with both rd=x0 and nzimm=0 encodes the C.NOP instruction; the remaining
 * code points with either rd=x0 or nzimm=0 encode HINTs.
 */
RVOP(caddi, { rv->X[ir->rd] += (int16_t) ir->imm; })

/* C.JAL */
RVOP(cjal, {
    rv->X[rv_reg_ra] = PC + 2;
    PC += ir->imm;
    struct rv_insn *taken = ir->branch_taken;
    if (taken) {
#if RV32_HAS(JIT)
        RVOP_PROBE_TARGET(taken, PC, end_op);
#endif

#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            RVOP_CHAIN_TAIL(rv, taken, cycle, PC);
        }
    }
    goto end_op;
})

/* C.LI loads the sign-extended 6-bit immediate, imm, into register rd.
 * C.LI expands into addi rd, x0, imm[5:0].
 * C.LI is only valid when rd=x0; the code points with rd=x0 encode HINTs.
 */
RVOP(cli, { rv->X[ir->rd] = ir->imm; })

/* C.ADDI16SP is used to adjust the stack pointer in procedure prologues
 * and epilogues. It expands into addi x2, x2, nzimm[9:4].
 * C.ADDI16SP is only valid when nzimm'=0; the code point with nzimm=0 is
 * reserved.
 */
RVOP(caddi16sp, { rv->X[ir->rd] += ir->imm; })

/* C.LUI loads the non-zero 6-bit immediate field into bits 17–12 of the
 * destination register, clears the bottom 12 bits, and sign-extends bit
 * 17 into all higher bits of the destination.
 * C.LUI expands into lui rd, nzimm[17:12].
 * C.LUI is only valid when rd'={x0, x2}, and when the immediate is not equal
 * to zero.
 */
RVOP(clui, { rv->X[ir->rd] = ir->imm; })

/* C.SRLI is a CB-format instruction that performs a logical right shift
 * of the value in register rd' then writes the result to rd'. The shift
 * amount is encoded in the shamt field. C.SRLI expands into srli rd',
 * rd', shamt[5:0].
 */
RVOP(csrli, { rv->X[ir->rs1] >>= ir->shamt; })

/* C.SRAI is defined analogously to C.SRLI, but instead performs an
 * arithmetic right shift. C.SRAI expands to srai rd', rd', shamt[5:0].
 */
RVOP(csrai, {
    const uint32_t mask = 0x80000000 & rv->X[ir->rs1];
    rv->X[ir->rs1] >>= ir->shamt;
    for (unsigned int i = 0; i < ir->shamt; ++i)
        rv->X[ir->rs1] |= mask >> i;
})

/* C.ANDI is a CB-format instruction that computes the bitwise AND of the
 * value in register rd' and the sign-extended 6-bit immediate, then writes
 * the result to rd'. C.ANDI expands to andi rd', rd', imm[5:0].
 */
RVOP(candi, { rv->X[ir->rs1] &= ir->imm; })

/* C.SUB */
RVOP(csub, { rv->X[ir->rd] = rv->X[ir->rs1] - rv->X[ir->rs2]; })

/* C.XOR */
RVOP(cxor, { rv->X[ir->rd] = rv->X[ir->rs1] ^ rv->X[ir->rs2]; })

RVOP(cor, { rv->X[ir->rd] = rv->X[ir->rs1] | rv->X[ir->rs2]; })

RVOP(cand, { rv->X[ir->rd] = rv->X[ir->rs1] & rv->X[ir->rs2]; })

/* C.J performs an unconditional control transfer. The offset is sign-extended
 * and added to the pc to form the jump target address.
 * C.J can therefore target a ±2 KiB range.
 * C.J expands to jal x0, offset[11:1].
 */
RVOP(cj, {
    PC += ir->imm;
    struct rv_insn *taken = ir->branch_taken;
    if (taken) {
#if RV32_HAS(JIT)
        RVOP_PROBE_TARGET(taken, PC, end_op);
#endif
#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            RVOP_CHAIN_TAIL(rv, taken, cycle, PC);
        }
    }
    goto end_op;
})

/* C.BEQZ performs conditional control transfers. The offset is sign-extended
 * and added to the pc to form the branch target address.
 * It can therefore target a ±256 B range. C.BEQZ takes the branch if the
 * value in register rs1' is zero. It expands to beq rs1', x0, offset[8:1].
 */
RVOP(cbeqz, {
    if (rv->X[ir->rs1]) {
        is_branch_taken = false;
        struct rv_insn *untaken = ir->branch_untaken;
        if (!untaken)
            goto nextop;
#if RV32_HAS(JIT)
        RVOP_PROBE_TARGET(untaken, PC + 2, nextop);
#endif
        PC += 2;
#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            RVOP_CHAIN_TAIL(rv, untaken, cycle, PC);
        }

        goto end_op;
    }
    is_branch_taken = true;
    PC += ir->imm;
    struct rv_insn *taken = ir->branch_taken;
    if (taken) {
#if RV32_HAS(JIT)
        RVOP_PROBE_TARGET(taken, PC, end_op);
#endif
#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            RVOP_CHAIN_TAIL(rv, taken, cycle, PC);
        }
    }
    goto end_op;
})

/* C.BEQZ */
RVOP(cbnez, {
    if (!rv->X[ir->rs1]) {
        is_branch_taken = false;
        struct rv_insn *untaken = ir->branch_untaken;
        if (!untaken)
            goto nextop;
#if RV32_HAS(JIT)
        RVOP_PROBE_TARGET(untaken, PC + 2, nextop);
#endif
        PC += 2;
#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            RVOP_CHAIN_TAIL(rv, untaken, cycle, PC);
        }

        goto end_op;
    }
    is_branch_taken = true;
    PC += ir->imm;
    struct rv_insn *taken = ir->branch_taken;
    if (taken) {
#if RV32_HAS(JIT)
        RVOP_PROBE_TARGET(taken, PC, end_op);
#endif
#if RV32_HAS(SYSTEM)
        if (!rv->trap_cnt)
#endif
        {
            RVOP_CHAIN_TAIL(rv, taken, cycle, PC);
        }
    }
    goto end_op;
})

/* C.SLLI is a CI-format instruction that performs a logical left shift of
 * the value in register rd then writes the result to rd. The shift amount
 * is encoded in the shamt field. C.SLLI expands into slli rd, rd, shamt[5:0].
 */
RVOP(cslli, { rv->X[ir->rd] <<= (uint8_t) ir->imm; })

/* C.LWSP */
RVOP(clwsp, {
    const uint32_t addr = rv->X[rv_reg_sp] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, LOAD, true, 1);
    MEM_LOAD(rv->X[ir->rd], MEM_READ_W(rv, addr));
})

/* C.JR expands to jalr x0, 0(rs1), which clears the target's low bit. */
RVOP(cjr, {
    PC = rv->X[ir->rs1] & ~1U;
    LOOKUP_OR_UPDATE_BRANCH_HISTORY_TABLE();
    goto end_op;
})

/* C.MV */
RVOP(cmv, { rv->X[ir->rd] = rv->X[ir->rs2]; })

/* C.EBREAK */
RVOP(cebreak, {
    rv->compressed = true;
    rv->csr_cycle = cycle;
    rv->PC = PC;
    rv->io.on_ebreak(rv);
    return true;
})

/* C.JALR */
RVOP(cjalr, {
    /* Unconditional jump and store PC+2 to ra */
    const uint32_t jump_to = rv->X[ir->rs1] & ~1U;
    rv->X[rv_reg_ra] = PC + 2;
    PC = jump_to;
    LOOKUP_OR_UPDATE_BRANCH_HISTORY_TABLE();
    goto end_op;
})

/* C.ADD adds the values in registers rd and rs2 and writes the result to
 * register rd.
 * C.ADD expands into add rd, rd, rs2.
 * C.ADD is only valid when rs2=x0; the code points with rs2=x0 correspond to
 * the C.JALR and C.EBREAK instructions. The code points with rs2=x0 and rd=x0
 * are HINTs.
 */
RVOP(cadd, { rv->X[ir->rd] = rv->X[ir->rs1] + rv->X[ir->rs2]; })

/* C.SWSP */
RVOP(cswsp, {
    const uint32_t addr = rv->X[rv_reg_sp] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, STORE, true, 1);
    const uint32_t value = rv->X[ir->rs2];
    MEM_WRITE_W(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})
#endif

#if RV32_HAS(EXT_C) && RV32_HAS(EXT_F)
/* C.FLWSP */
RVOP(cflwsp, {
    const uint32_t addr = rv->X[rv_reg_sp] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, LOAD, false, 1);
    MEM_LOAD_F32(ir->rd, MEM_READ_W(rv, addr));
})

/* C.FSWSP */
RVOP(cfswsp, {
    const uint32_t addr = rv->X[rv_reg_sp] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, STORE, false, 1);
    const uint32_t value = rv->F[ir->rs2].v;
    MEM_WRITE_W(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})

/* C.FLW */
RVOP(cflw, {
    const uint32_t addr = rv->X[ir->rs1] + (uint32_t) ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, LOAD, false, 1);
    MEM_LOAD_F32(ir->rd, MEM_READ_W(rv, addr));
})

/* C.FSW */
RVOP(cfsw, {
    const uint32_t addr = rv->X[ir->rs1] + (uint32_t) ir->imm;
    RV_EXC_MISALIGN_HANDLER(3, STORE, false, 1);
    const uint32_t value = rv->F[ir->rs2].v;
    MEM_WRITE_W(rv, addr, value);
#if RV32_HAS(ARCH_TEST)
    check_tohost_write(rv, addr, value);
#endif
})
#endif

#if RV32_HAS(EXT_C) && RV32_HAS(EXT_D)
/* C.FLD, C.FLDSP, C.FSD, and C.FSDSP are FLD and FSD with a compressed
 * encoding.
 */
RVOP(cfld, {
    const uint32_t addr = rv->X[ir->rs1] + (uint32_t) ir->imm;
    RV_EXC_MISALIGN_HANDLER(7, LOAD, true, 1);
    const uint32_t lo = MEM_READ_W(rv, addr);
    const uint32_t hi = MEM_ACCESS_FAULTED() ? 0 : MEM_READ_W(rv, addr + 4);
    if (!MEM_ACCESS_FAULTED()) {
        rv->F[ir->rd].v = lo;
        rv->F_hi[ir->rd] = hi;
    }
})

RVOP(cfldsp, {
    const uint32_t addr = rv->X[rv_reg_sp] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(7, LOAD, true, 1);
    const uint32_t lo = MEM_READ_W(rv, addr);
    const uint32_t hi = MEM_ACCESS_FAULTED() ? 0 : MEM_READ_W(rv, addr + 4);
    if (!MEM_ACCESS_FAULTED()) {
        rv->F[ir->rd].v = lo;
        rv->F_hi[ir->rd] = hi;
    }
})

RVOP(cfsd, {
    const uint32_t addr = rv->X[ir->rs1] + (uint32_t) ir->imm;
    RV_EXC_MISALIGN_HANDLER(7, STORE, true, 1);
    MEM_WRITE_W(rv, addr, rv->F[ir->rs2].v);
    if (!MEM_ACCESS_FAULTED())
        MEM_WRITE_W(rv, addr + 4, rv->F_hi[ir->rs2]);
})

RVOP(cfsdsp, {
    const uint32_t addr = rv->X[rv_reg_sp] + ir->imm;
    RV_EXC_MISALIGN_HANDLER(7, STORE, true, 1);
    MEM_WRITE_W(rv, addr, rv->F[ir->rs2].v);
    if (!MEM_ACCESS_FAULTED())
        MEM_WRITE_W(rv, addr + 4, rv->F_hi[ir->rs2]);
})
#endif

/* RV32Zba Standard Extension */

#if RV32_HAS(Zba)

/* SH1ADD */
RVOP(sh1add, { rv->X[ir->rd] = (rv->X[ir->rs1] << 1) + rv->X[ir->rs2]; })

/* SH2ADD */
RVOP(sh2add, { rv->X[ir->rd] = (rv->X[ir->rs1] << 2) + rv->X[ir->rs2]; })

/* SH3ADD */
RVOP(sh3add, { rv->X[ir->rd] = (rv->X[ir->rs1] << 3) + rv->X[ir->rs2]; })

#endif

/* RV32Zbb Standard Extension */

#if RV32_HAS(Zbb)

/* ANDN */
RVOP(andn, { rv->X[ir->rd] = rv->X[ir->rs1] & (~rv->X[ir->rs2]); })

/* ORN */
RVOP(orn, { rv->X[ir->rd] = rv->X[ir->rs1] | (~rv->X[ir->rs2]); })

/* XNOR */
RVOP(xnor, { rv->X[ir->rd] = ~(rv->X[ir->rs1] ^ rv->X[ir->rs2]); })

/* CLZ */
RVOP(clz, {
    if (rv->X[ir->rs1])
        rv->X[ir->rd] = rv_clz(rv->X[ir->rs1]);
    else
        rv->X[ir->rd] = 32;
})

/* CTZ */
RVOP(ctz, {
    if (rv->X[ir->rs1])
        rv->X[ir->rd] = rv_ctz(rv->X[ir->rs1]);
    else
        rv->X[ir->rd] = 32;
})

/* CPOP */
RVOP(cpop, { rv->X[ir->rd] = rv_popcount(rv->X[ir->rs1]); })

/* MAX */
RVOP(max, {
    const int32_t x = rv->X[ir->rs1];
    const int32_t y = rv->X[ir->rs2];
    rv->X[ir->rd] = x > y ? rv->X[ir->rs1] : rv->X[ir->rs2];
})

/* MIN */
RVOP(min, {
    const int32_t x = rv->X[ir->rs1];
    const int32_t y = rv->X[ir->rs2];
    rv->X[ir->rd] = x < y ? rv->X[ir->rs1] : rv->X[ir->rs2];
})

/* MAXU */
RVOP(maxu, {
    const uint32_t x = rv->X[ir->rs1];
    const uint32_t y = rv->X[ir->rs2];
    rv->X[ir->rd] = x > y ? rv->X[ir->rs1] : rv->X[ir->rs2];
})

/* MINU */
RVOP(minu, {
    const uint32_t x = rv->X[ir->rs1];
    const uint32_t y = rv->X[ir->rs2];
    rv->X[ir->rd] = x < y ? rv->X[ir->rs1] : rv->X[ir->rs2];
})

/* SEXT.B */
RVOP(sextb, {
    rv->X[ir->rd] = rv->X[ir->rs1] & 0xff;
    if (rv->X[ir->rs1] & (1U << 7))
        rv->X[ir->rd] |= 0xffffff00;
})

/* SEXT.H */
RVOP(sexth, {
    rv->X[ir->rd] = rv->X[ir->rs1] & 0xffff;
    if (rv->X[ir->rs1] & (1U << 15))
        rv->X[ir->rd] |= 0xffff0000;
})

/* ZEXT.H */
RVOP(zexth, { rv->X[ir->rd] = rv->X[ir->rs1] & 0x0000ffff; })

/* ROL */
RVOP(rol, {
    const unsigned int shamt = rv->X[ir->rs2] & 0b11111;
    rv->X[ir->rd] =
        (rv->X[ir->rs1] << shamt) | (rv->X[ir->rs1] >> ((32 - shamt) & 31));
})

/* ROR */
RVOP(ror, {
    const unsigned int shamt = rv->X[ir->rs2] & 0b11111;
    rv->X[ir->rd] =
        (rv->X[ir->rs1] >> shamt) | (rv->X[ir->rs1] << ((32 - shamt) & 31));
})

/* RORI */
RVOP(rori, {
    const unsigned int shamt = ir->imm & 0b11111;
    rv->X[ir->rd] =
        (rv->X[ir->rs1] >> shamt) | (rv->X[ir->rs1] << ((32 - shamt) & 31));
})

/* ORCB */
RVOP(orcb, {
    const uint32_t x = rv->X[ir->rs1];
    rv->X[ir->rd] = 0;
    for (int i = 0; i < 4; i++)
        if (x & (0xffu << (i * 8)))
            rv->X[ir->rd] |= 0xffu << (i * 8);
})

/* REV8 */
RVOP(rev8, {
    rv->X[ir->rd] =
        (((rv->X[ir->rs1] & 0xffU) << 24) | ((rv->X[ir->rs1] & 0xff00U) << 8) |
         ((rv->X[ir->rs1] & 0xff0000U) >> 8) |
         ((rv->X[ir->rs1] & 0xff000000U) >> 24));
})

#endif

/* RV32Zbc Standard Extension */

#if RV32_HAS(Zbc)

/* CLMUL */
RVOP(clmul, {
    uint32_t output = 0;
    for (int i = 0; i < 32; i++)
        if ((rv->X[ir->rs2] >> i) & 1)
            output ^= rv->X[ir->rs1] << i;
    rv->X[ir->rd] = output;
})

/* CLMULH */
RVOP(clmulh, {
    uint32_t output = 0;
    for (int i = 1; i < 32; i++)
        if ((rv->X[ir->rs2] >> i) & 1)
            output ^= rv->X[ir->rs1] >> (32 - i);
    rv->X[ir->rd] = output;
})

/* CLMULR */
RVOP(clmulr, {
    uint32_t output = 0;
    for (int i = 0; i < 32; i++)
        if ((rv->X[ir->rs2] >> i) & 1)
            output ^= rv->X[ir->rs1] >> (32 - i - 1);
    rv->X[ir->rd] = output;
})

#endif

/* RV32Zbs Standard Extension */

#if RV32_HAS(Zbs)

/* BCLR */
RVOP(bclr, {
    const unsigned int index = rv->X[ir->rs2] & (32 - 1);
    rv->X[ir->rd] = rv->X[ir->rs1] & (~(1U << index));
})

/* BCLRI */
RVOP(bclri, {
    const unsigned int index = ir->imm & (32 - 1);
    rv->X[ir->rd] = rv->X[ir->rs1] & (~(1U << index));
})

/* BEXT */
RVOP(bext, {
    const unsigned int index = rv->X[ir->rs2] & (32 - 1);
    rv->X[ir->rd] = (rv->X[ir->rs1] >> index) & 1;
})

/* BEXTI */
RVOP(bexti, {
    const unsigned int index = ir->imm & (32 - 1);
    rv->X[ir->rd] = (rv->X[ir->rs1] >> index) & 1;
})

/* BINV */
RVOP(binv, {
    const unsigned int index = rv->X[ir->rs2] & (32 - 1);
    rv->X[ir->rd] = rv->X[ir->rs1] ^ (1U << index);
})

/* BINVI */
RVOP(binvi, {
    const unsigned int index = ir->imm & (32 - 1);
    rv->X[ir->rd] = rv->X[ir->rs1] ^ (1U << index);
})

/* BSET */
RVOP(bset, {
    const unsigned int index = rv->X[ir->rs2] & (32 - 1);
    rv->X[ir->rd] = rv->X[ir->rs1] | (1U << index);
})

/* BSETI */
RVOP(bseti, {
    const unsigned int index = ir->imm & (32 - 1);
    rv->X[ir->rd] = rv->X[ir->rs1] | (1U << index);
})

#endif

#if RV32_HAS(EXT_V)
/* Vector helpers raise traps several calls deep, where the instruction's PC
 * is out of scope, and RVOP_SYNC_PC is a no-op in user mode. Sync PC on entry
 * to every vector op so mepc names the trapping instruction, not its block,
 * keeping the accounting and system-mode sync the generic macro does.
 */
#pragma push_macro("RVOP_SYNC_PC")
#undef RVOP_SYNC_PC
#define RVOP_SYNC_PC(rv, PC)           \
    do {                               \
        t1c_count_block_entry(ir, PC); \
        RVOP_SYNC_PC_ACCESS(rv, PC);   \
        (rv)->PC = (PC);               \
    } while (0)
#include "rv32_v_template.c"
#pragma pop_macro("RVOP_SYNC_PC")
#endif
