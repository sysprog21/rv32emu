# Unit tests for rv32emu components
#
# Uses test-framework templates from mk/common.mk

ifndef _MK_TESTS_INCLUDED
_MK_TESTS_INCLUDED := 1

# Test Definitions using Templates

# Cache test: tests LFU cache implementation
# Extra subdir needed for lfu outputs
$(eval $(call test-framework,cache,test-cache.o,$(OUT)/cache.o $(OUT)/mpool.o,$(OUT)/cache/lfu))

ifeq ($(T2C_ENABLED),1)
# Native binding side index: replacement and scoped invalidation
.PHONY: run-test-aot-cache
$(eval $(call test-framework,aot-cache,test-aot-cache.o,$(OUT)/aot_cache.o,))
$(eval $(call run-test-simple,aot-cache))
tests: run-test-aot-cache
ifeq ($(call has,SYSTEM),1)
# Test a whole emulator source file in isolation: compile it with one section
# per function and let the linker drop what the test does not reach.
# $(1): test name, $(2): source file, $(3): extra objects and prerequisites,
# $(4): extra compiler flags
define isolated-source-test
.PHONY: run-test-$(1)
$$(eval $$(call test-framework,$(1),test-$(1).o,$$(OUT)/$(1)-impl.o $(filter %.o,$(3)),))
$$(OUT)/$(1)-impl.o: $(2) $$(CONFIG_HEADER) $(filter-out %.o,$(3)) | $$(OUT)
	$$(Q)$$(CC) $$(CFLAGS) $(4) -ffunction-sections -fdata-sections \
	    -MMD -MF $$@.d -c $$< -o $$@
ifeq ($$(UNAME_S),Darwin)
$$(OUT)/$(1)/test-$(1): LDFLAGS += -Wl,-dead_strip
else
$$(OUT)/$(1)/test-$(1): LDFLAGS += -Wl,--gc-sections
endif
$$(eval $$(call run-test-simple,$(1)))
tests: run-test-$(1)
endef

# Exercise the actual lookup with controlled mappings and artifact entries.
$(eval $(call isolated-source-test,aot-lookup,src/aot.c,$(OUT)/aot_hash.o $(OUT)/aot-abi.h,-include $(OUT)/aot-abi.h))
$(eval $(call isolated-source-test,mmu-code,src/system.c,,))
endif
endif

# Block-edge test: verifies predecessor ownership and target-first unlinking
$(eval $(call test-framework,block-edge,test-block-edge.o,,))

# Memory pool: extension preserves live chunks and calloc clears reused slots
$(eval $(call test-framework,mpool,test-mpool.o,$(OUT)/mpool.o,))
$(eval $(call run-test-simple,mpool))

# Map test: tests red-black tree map implementation
$(eval $(call test-framework,map,test-map.o mt19937.o,$(OUT)/map.o,))

# Path test: tests path utility functions
$(eval $(call test-framework,path,test-path.o,$(OUT)/utils.o,))

# Hashed set: generations, collisions, capacity limits, and key zero
$(eval $(call test-framework,set,test-set.o,$(OUT)/utils.o,))

# IO test: guest memory accessors reject out-of-range addresses
$(eval $(call test-framework,io,test-io.o,$(OUT)/io.o $(OUT)/log.o,))

# Decode test: reserved encodings and JIT indirect-target history updates
$(eval $(call test-framework,decode,test-decode.o,$(OUT)/decode.o,))

# Constant propagation test: folded and strength-reduced operations keep their
# results
$(eval $(call test-framework,constopt,test-constopt.o,,))

# ELF test: rejects malformed ELF input without reading outside the file
$(eval $(call test-framework,elf,test-elf.o,$(OUT)/elf.o $(OUT)/io.o $(OUT)/map.o $(OUT)/utils.o $(OUT)/log.o,))

# Test Runners

# Cache test uses file comparison (input -> output -> compare with expected)
$(eval $(call run-test-compare,cache,cache-new cache-put cache-get cache-replace cache-multi))
$(eval $(call run-test-simple,block-edge))

# Map and path tests use simple exit code checking
$(eval $(call run-test-simple,map))
$(eval $(call run-test-simple,path))
$(eval $(call run-test-simple,set))
$(eval $(call run-test-simple,elf))
$(eval $(call run-test-simple,io))
$(eval $(call run-test-simple,decode))
$(eval $(call run-test-simple,constopt))

# Main Test Target

tests: run-test-cache run-test-block-edge run-test-map run-test-path run-test-elf run-test-io run-test-decode run-test-set run-test-constopt run-test-mpool

# Effective privilege and permission rules also cover MPRV without firmware.
ifeq ($(CONFIG_SYSTEM),y)
$(eval $(call test-framework,mmu-context,test-mmu-context.o,,))
$(eval $(call run-test-simple,mmu-context))
tests: run-test-mmu-context
endif

# Integration Tests (run emulator with test programs)

LOG_FILTER := sed -E '/^[0-9]{2}:[0-9]{2}:[0-9]{2} /d'

# check-test(flags, binary, name, filter, expected, optional runner)
define check-test
$(Q)true; \
$(PRINTF) "Running $(3) ... "; \
OUTPUT_FILE="$$(mktemp)"; \
trap '$(RM) "$$OUTPUT_FILE"' 0; \
if (LC_ALL=C $(if $(6),$(6),$(BIN)) $(1) $(2) > "$$OUTPUT_FILE") && \
   [ "$$(cat "$$OUTPUT_FILE" | $(LOG_FILTER) | $(4))" = "$(5)" ]; then \
    $(call notice, [OK]); \
else \
    $(PRINTF) "Failed.\n"; \
    exit 1; \
fi
endef

# Check test definitions
CHECK_ELF_FILES :=
ifeq ($(CONFIG_EXT_M),y)
CHECK_ELF_FILES += puzzle fcalc pi
endif

EXPECTED_hello = Hello World!
EXPECTED_puzzle = success in 2005 trials
EXPECTED_fcalc = Performed 12 tests, 0 failures, 100% success rate.
EXPECTED_pi = 3.141592653589793238462643383279502884197169399375105820974944592307816406286208998628034825342117067982148086
EXPECTED_fused-misalign = fused misalign passed
EXPECTED_block-eviction = block eviction OK
EXPECTED_lrsc = LR/SC reservation OK
EXPECTED_jit-alu-alias = JIT ALU aliases OK
EXPECTED_jit-indirect-targets = JIT indirect targets OK
EXPECTED_jit-identity-normalize = JIT identity normalize OK
EXPECTED_jit-signed-div = JIT signed division OK
EXPECTED_jit-muldiv = JIT multiply/divide OK
EXPECTED_jit-compare = JIT compare OK
EXPECTED_jit-shift = JIT register shifts OK
EXPECTED_jit-spill-loop = JIT spill loop OK
EXPECTED_jit-direct-successor = JIT direct successor OK
EXPECTED_jit-carry = JIT carry OK
EXPECTED_jit-branch-successor = JIT branch successor OK
EXPECTED_jit-region-traps = JIT region traps OK
EXPECTED_jit-bit-loop = JIT bit loop OK
EXPECTED_jit-scaled-add = JIT scaled add OK
EXPECTED_jit-cflw = JIT compressed FP OK
EXPECTED_jit-mul = JIT multiply OK
EXPECTED_const-arith = constant arithmetic OK
EXPECTED_const-shift = constant shifts OK
EXPECTED_const-operand = constant operands OK
EXPECTED_const-coperand = compressed constant operands OK
EXPECTED_cjump-odd = compressed odd jumps OK
EXPECTED_amo-align = AMO alignment OK
EXPECTED_jit-misalign = JIT misaligned accesses OK
EXPECTED_jit-cycles = JIT cycle counts OK
EXPECTED_jit-memory-address = JIT memory address OK
EXPECTED_register-loop = register loop OK
EXPECTED_epc-align = epc alignment OK
EXPECTED_load-x0 = load into x0 OK
EXPECTED_loop-shapes = loop shapes OK
EXPECTED_region-loop = region loop OK
EXPECTED_misalign-page-fault = misaligned page fault OK
EXPECTED_fused-page-fault = fused page fault OK
EXPECTED_amo-page-fault = AMO page fault OK
EXPECTED_jit-fencei = FENCE.I made the rewrite visible OK
EXPECTED_jit-fencei-rounds = FENCE.I rounds OK
EXPECTED_jit-fencei-loop = FENCE.I loop OK
EXPECTED_user-fence-align = user FENCE.I alignment OK
EXPECTED_user-fence-counter = user FENCE.I counter OK
EXPECTED_jit-interp-diff = JIT matches the interpreter OK
EXPECTED_syscall-zero-write = zero-length write passed
EXPECTED_trace_match = trace matcher corpus passed

check-hello: $(BIN)
	$(call check-test, , $(OUT)/hello.elf, hello.elf, uniq,$(EXPECTED_hello))

# Per-ELF check targets for parallelism (supports make -j)
define make-check-target
check-$(1): $(BIN) artifact
	$$(call check-test, , $$(OUT)/riscv32/$(1), $(1), uniq,$$(EXPECTED_$(1)))
endef
$(foreach e,$(CHECK_ELF_FILES),$(eval $(call make-check-target,$(e))))

# Guest regression programs are compiled from source, so they need a RISC-V
# cross compiler.  Target the base integer ISA: the same programs must run on
# emulators built with any optional extension disabled.
GUEST_CFLAGS := -march=rv32i -mabi=ilp32
GUEST_CHECKS := fused-misalign syscall-zero-write
GUEST_CHECK_TARGETS :=
GUEST_ASM_CHECK_TARGETS :=
SYSTEM_ASM_CHECK_TARGETS :=
# Every check below runs a user-mode guest ELF, which a system-mode emulator
# can only load with the ELF loader selected; otherwise it expects a kernel
# image and the program never runs.
RUN_USER_ELF :=
ifneq ($(CONFIG_SYSTEM),y)
RUN_USER_ELF := y
else ifeq ($(CONFIG_ELF_LOADER),y)
RUN_USER_ELF := y
endif

ifneq ($(CROSS_COMPILE),)
ifneq ($(CONFIG_RV32E),y)
ifneq ($(filter check,$(MAKECMDGOALS)),)
# Freestanding regressions need no rv32 libc multilib, but they do need the
# assembler and linker to accept each ISA string in use. Probe every one,
# because a toolchain that handles rv32i need not handle rv32imc.
guest-asm-arch-works = $(shell printf '' | $(CROSS_COMPILE)gcc -march=$(1) \
	-mabi=ilp32 -nostdlib -static -Wl,-e,0 -x assembler -o /dev/null - \
	>/dev/null 2>&1 && echo y)
GUEST_ASM_WORKS := $(call guest-asm-arch-works,rv32i)
GUEST_ASM_M_WORKS := $(call guest-asm-arch-works,rv32im)
GUEST_ASM_FC_WORKS := $(call guest-asm-arch-works,rv32ifc)
GUEST_ASM_C_WORKS := $(call guest-asm-arch-works,rv32ic)
GUEST_ASM_MC_WORKS := $(call guest-asm-arch-works,rv32imc)
GUEST_ASM_A_WORKS := $(call guest-asm-arch-works,rv32ia)
GUEST_ASM_ZBB_WORKS := $(call guest-asm-arch-works,rv32i_zbb)
GUEST_ASM_ZBA_WORKS := $(call guest-asm-arch-works,rv32i_zba)
GUEST_ASM_A_ZICSR_WORKS := $(call guest-asm-arch-works,rv32ia_zicsr)
GUEST_ASM_ZICSR_WORKS := $(call guest-asm-arch-works,rv32i_zicsr)
GUEST_ASM_M_ZICSR_WORKS := $(call guest-asm-arch-works,rv32im_zicsr)
GUEST_ASM_FENCEI_WORKS := $(call guest-asm-arch-works,rv32i_zifencei)
GUEST_ASM_M_FENCEI_WORKS := $(call guest-asm-arch-works,rv32im_zifencei)
GUEST_ASM_FENCEI_ZICSR_WORKS := $(call guest-asm-arch-works,rv32i_zicsr_zifencei)
GUEST_ASM_A_ZICSR_FENCEI_WORKS := \
    $(call guest-asm-arch-works,rv32ia_zicsr_zifencei)
GUEST_ASM_C_ZICSR_WORKS := $(call guest-asm-arch-works,rv32ic_zicsr)
GUEST_ASM_V_ZICSR_WORKS := $(call guest-asm-arch-works,rv32imv_zicsr)
GUEST_ASM_F_ZICSR_WORKS := $(call guest-asm-arch-works,rv32imf_zicsr)
GUEST_ASM_FD_ZICSR_WORKS := $(call guest-asm-arch-works,rv32imfd_zicsr)

# A flat supervisor kernel exercises MMIO-mode TLBs without a guest libc.
ifeq ($(CONFIG_SYSTEM),y)
ifneq ($(CONFIG_ELF_LOADER),y)
ifeq ($(CONFIG_Zicsr)$(CONFIG_EXT_A)$(GUEST_ASM_A_ZICSR_WORKS),yyy)
ifneq ($(shell command -v $(CROSS_COMPILE)objcopy 2>/dev/null),)
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_ZICSR_WORKS),yy)
SYSTEM_ASM_CHECK_TARGETS += check-system-decode-trap
endif
ifeq ($(CONFIG_Zba)$(GUEST_ASM_ZBA_WORKS)$(GUEST_ASM_ZICSR_WORKS),yyy)
SYSTEM_ASM_CHECK_TARGETS += check-system-zba
endif
SYSTEM_ASM_CHECK_TARGETS += check-system-fetch-retry \
    check-system-fetch-retry-nested check-system-mmu-cache check-system-trap-cycles \
    check-system-trap-resume check-system-sfence-asid check-system-mmu-priv \
    check-system-load-x0 check-system-load-x0-bare
SYSTEM_ASM_CHECK_TARGETS += check-system-interrupt-dispatch \
    check-system-interrupt-dispatch-indirect \
    check-system-interrupt-dispatch-long-handler check-system-wfi \
    check-system-fence-stale-fetch check-system-shared-code \
    check-system-interrupt-fault check-system-interrupt-fault-switch \
    check-system-amo check-system-csr check-system-priv \
    check-system-misalign-page
ifeq ($(CONFIG_Zifencei)$(GUEST_ASM_A_ZICSR_FENCEI_WORKS),yy)
SYSTEM_ASM_CHECK_TARGETS += check-system-jit-eviction check-system-fence-shared \
    check-system-native-retire check-system-native-retire-cold \
    check-system-native-retire-store check-system-native-retire-mmio \
    check-system-native-retire-fused check-system-native-retire-sfence \
    check-system-native-retire-multi-load check-system-native-retire-multi-store \
    check-system-native-retire-cycles check-system-native-retire-amo \
    check-system-native-retire-inner check-system-native-retire-inner-store \
    check-system-native-retire-x0-mmio
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_ZICSR_WORKS),yy)
SYSTEM_ASM_CHECK_TARGETS += check-system-native-retire-rvc \
    check-system-native-retire-rvc-store
endif
endif
else
$(info Skipping system MMU regression: $(CROSS_COMPILE)objcopy is unavailable)
endif
endif
endif
endif

ifeq ($(GUEST_ASM_WORKS)$(RUN_USER_ELF),yy)
# Block-cache replacement is exercised by every execution mode.
GUEST_ASM_CHECK_TARGETS := check-block-eviction
GUEST_ASM_CHECK_TARGETS += check-const-shift check-load-x0
ifeq ($(CONFIG_Zbb)$(GUEST_ASM_ZBB_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-rotate-zero
endif
ifneq ($(CONFIG_SYSTEM),y)
GUEST_ASM_CHECK_TARGETS += check-register-loop check-loop-shapes check-t2c-load-x0
GUEST_ASM_CHECK_TARGETS += check-region-loop
ifeq ($(CONFIG_JIT)$(T1C_STATS),y1)
GUEST_ASM_CHECK_TARGETS += check-t1c-compile-trace check-region-loop-stats
endif
ifeq ($(CONFIG_JIT)$(T1C_STATS)$(CONFIG_EXT_A)$(GUEST_ASM_A_WORKS),y1yy)
GUEST_ASM_CHECK_TARGETS += check-jit-blocker-stats check-jit-blocker-stats-load \
	check-jit-blocker-stats-store
endif
# Short loops reach T1 through loop detection, which needs the profiler.
ifeq ($(CONFIG_JIT),y)
ifneq ($(CONFIG_ARCH_TEST),y)
GUEST_ASM_CHECK_TARGETS += check-jit-loop-profile
endif
endif
ifeq ($(CONFIG_Zicsr)$(GUEST_ASM_ZICSR_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-register-loop-cycles check-loop-shapes-csr
GUEST_ASM_CHECK_TARGETS += check-epc-align
endif
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-loop-shapes-rvc check-region-loop-rvc
endif
endif
# LR/SC runs in the interpreter under every configuration, since the pair is
# marked untranslatable, so this needs only the A extension.
ifeq ($(CONFIG_EXT_A)$(GUEST_ASM_A_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-lrsc
endif
ifeq ($(CONFIG_EXT_A)$(CONFIG_Zicsr)$(GUEST_ASM_A_ZICSR_WORKS),yyy)
GUEST_ASM_CHECK_TARGETS += check-amo-align
endif
ifeq ($(CONFIG_EXT_M)$(GUEST_ASM_M_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-const-arith check-const-operand
endif
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-const-coperand check-cjump-odd
endif
# A directly loaded system program has no handler for its own page faults.
# fused-page-fault also passes unfused; it exercises fused records only with
# CONFIG_MOP_FUSION.
ifeq ($(CONFIG_SYSTEM)$(CONFIG_ELF_LOADER)$(CONFIG_Zicsr)$(GUEST_ASM_ZICSR_WORKS),yyyy)
GUEST_ASM_CHECK_TARGETS += check-insn-page-fault check-misalign-page-fault \
	check-fused-page-fault
ifeq ($(CONFIG_EXT_A)$(GUEST_ASM_A_ZICSR_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-amo-page-fault
endif
endif
# Every interpreter and JIT honor FENCE.I. The loop guest multiplies.
ifeq ($(CONFIG_Zifencei)$(GUEST_ASM_FENCEI_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-fencei check-jit-fencei-rounds
ifeq ($(CONFIG_EXT_M)$(GUEST_ASM_M_FENCEI_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-fencei-loop
endif
# These two read argc from the user stack and rely on the load-time ELF scan,
# which exist only without system mode.
ifeq ($(CONFIG_Zicsr)$(GUEST_ASM_FENCEI_ZICSR_WORKS),yy)
ifneq ($(CONFIG_SYSTEM),y)
GUEST_ASM_CHECK_TARGETS += check-user-fence-align check-user-fence-counter
endif
endif
endif
# The jit-* programs assert tier-1 code generation, so they prove nothing when
# the emulator under test has no JIT. Report them as skipped rather than
# passing them through the interpreter and reporting green.
ifeq ($(CONFIG_JIT),y)
ifeq ($(CONFIG_EXT_F)$(CONFIG_EXT_C)$(GUEST_ASM_FC_WORKS),yyy)
GUEST_ASM_CHECK_TARGETS += check-jit-cflw
endif
ifeq ($(CONFIG_Zba)$(GUEST_ASM_ZBA_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-zba check-jit-spill-loop-zba \
	check-jit-spill-loop-region-zba
endif
GUEST_ASM_CHECK_TARGETS += check-jit-alu-alias check-jit-indirect-targets
GUEST_ASM_CHECK_TARGETS += check-jit-memory-address check-jit-compare \
	check-jit-shift check-jit-spill-loop check-jit-direct-successor check-jit-carry \
	check-jit-branch-successor check-jit-spill-loop-region \
	check-jit-bit-loop check-jit-bit-loop-xor check-jit-bit-loop-clear \
	check-jit-scaled-add
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-memory-address-rvc \
	check-jit-direct-successor-rvc check-jit-branch-successor-rvc
endif
ifeq ($(CONFIG_EXT_M)$(GUEST_ASM_M_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-identity-normalize check-jit-signed-div \
	check-jit-interp-diff check-jit-mul check-jit-muldiv \
	check-jit-spill-loop-m check-jit-spill-loop-region-m
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_MC_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-interp-diff-rvc
endif
endif
# The jit-misalign programs need a user-mode emulator: system builds run them
# in supervisor mode, and only user mode lets JIT code skip the alignment
# checks, which the -nocsr variant, using no privileged state, exercises.
ifneq ($(CONFIG_SYSTEM),y)
GUEST_ASM_CHECK_TARGETS += check-jit-misalign-nocsr
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-misalign-nocsr-rvc
endif
# The full program installs a machine-mode trap vector and -nohandler reads the
# trap CSRs, so both need Zicsr, as does jit-cycles to read the counters.
ifeq ($(CONFIG_Zicsr)$(GUEST_ASM_ZICSR_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-misalign check-jit-misalign-nohandler \
	check-jit-cycles check-jit-spill-loop-csr check-jit-direct-successor-csr \
	check-jit-direct-successor-cycles check-jit-branch-successor-cycles \
	check-jit-region-traps check-jit-spill-loop-region-csr \
	check-jit-bit-loop-cycles check-jit-bit-loop-clear-cycles
ifeq ($(CONFIG_EXT_M)$(GUEST_ASM_M_ZICSR_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-spill-loop-m-csr \
	check-jit-spill-loop-region-m-csr
endif
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_ZICSR_WORKS),yy)
GUEST_ASM_CHECK_TARGETS += check-jit-misalign-rvc \
	check-jit-direct-successor-rvc-csr check-jit-direct-successor-rvc-cycles \
	check-jit-branch-successor-rvc-cycles check-jit-region-traps-rvc
endif
endif
endif
else
$(info Skipping JIT codegen regressions: CONFIG_JIT is not enabled)
endif
else ifneq ($(RUN_USER_ELF),y)
$(info Skipping guest regressions: system mode without CONFIG_ELF_LOADER cannot run user ELFs)
endif
# An auto-detected toolchain may lack an rv32i/ilp32 multilib; probe it so such
# a toolchain skips these programs instead of failing make check.
GUEST_CC_WORKS := $(shell printf 'int main(void) { return 0; }\n' | \
	$(CROSS_COMPILE)gcc $(GUEST_CFLAGS) -x c -o /dev/null - >/dev/null 2>&1 && \
	echo y)
ifneq ($(GUEST_CC_WORKS),y)
$(info Skipping guest regression programs: $(CROSS_COMPILE)gcc cannot build $(GUEST_CFLAGS) programs)
else ifeq ($(RUN_USER_ELF),y)
GUEST_CHECK_TARGETS := $(addprefix check-,$(GUEST_CHECKS))
endif
endif
endif
endif

# Build a freestanding guest program from tests/$(1).S for ISA $(2) and compare
# its output, so these report like every other check instead of staying silent.
# An optional suffix $(3) names a variant built for another ISA, or with the
# extra assembler flags in $(4).
guest-asm-build = $(CROSS_COMPILE)gcc -march=$(2) -mabi=ilp32 -nostdlib \
	-static -fno-pie -no-pie -Wl,-e,_start $(4) -o $(OUT)/$(1)$(3) tests/$(1).S
# The same, as a flat kernel linked at 0 and loaded raw from $(OUT)/$(1)$(3).bin.
system-asm-build = $(call guest-asm-build,$(1),$(2),$(3),$(4) \
	-Xlinker -Ttext=0 -Xlinker --build-id=none) && \
	$(CROSS_COMPILE)objcopy -O binary $(OUT)/$(1)$(3) $(OUT)/$(1)$(3).bin
# Checkers that read T1C diagnostics must find them in a JIT stats build.
T1C_REQUIRE_STATS = $(if $(filter y1,$(CONFIG_JIT)$(T1C_STATS)),--require-stats)
# System T1C compiles AMOs and CSR instructions (JIT_SYSTEM_HELPERS).
T1C_COMPILED_HELPERS = $(if $(filter y,$(CONFIG_JIT)),--compiled-helpers)

define guest-asm-check-target
.PHONY: check-$(1)$(3)
check-$(1)$(3): $$(BIN) tests/$(1).S | $$(OUT)
	$$(Q)$$(call guest-asm-build,$(1),$(2),$(3),$(4))
	$$(call check-test, , $$(OUT)/$(1)$(3), $(1)$(3), tail -n 1,$$(EXPECTED_$(1)))
endef

# system-asm-check-target(name, march, suffix, flags, expected, options): flat
# kernel linked at 0, loaded raw with optional emulator options, that prints
# EXPECTED_<name> on success.
define system-asm-check-target
.PHONY: check-$(1)$(3)
check-$(1)$(3): $$(BIN) tests/$(1).S | $$(OUT)
	$$(Q)$$(call system-asm-build,$(1),$(2),$(3),$(4))
	$$(call check-test,$(6) -k,$$(OUT)/$(1)$(3).bin,$(1)$(3),tail -n 1,$$(if $(5),$(5),$$(EXPECTED_$(1))))
endef

EXPECTED_system-decode-trap = SYSTEM decode trap OK
$(eval $(call system-asm-check-target,system-decode-trap,rv32ic_zicsr))
EXPECTED_system-mmu-priv = SYSTEM MMU privilege OK
$(eval $(call system-asm-check-target,system-mmu-priv,rv32ia_zicsr))
EXPECTED_system-sfence-asid = SYSTEM SFENCE ASID OK
$(eval $(call system-asm-check-target,system-sfence-asid,rv32ia_zicsr))
.PHONY: check-system-fetch-retry check-system-fetch-retry-nested
check-system-fetch-retry-nested: FETCH_RETRY_SUFFIX := -nested
check-system-fetch-retry-nested: FETCH_RETRY_FLAGS := -DFETCH_NESTED
check-system-fetch-retry check-system-fetch-retry-nested: $(BIN) tests/system-fetch-retry.S tests/test-system-fetch-retry.py tests/jit_profile.py | $(OUT)
	$(Q)$(call system-asm-build,system-fetch-retry,rv32ia_zicsr,$(FETCH_RETRY_SUFFIX),$(FETCH_RETRY_FLAGS))
	$(Q)python3 tests/test-system-fetch-retry.py $(BIN) $(OUT)/system-fetch-retry$(FETCH_RETRY_SUFFIX).bin \
	    $(T1C_REQUIRE_STATS) $(T1C_COMPILED_HELPERS) $(if $(FETCH_RETRY_SUFFIX),--nested)

.PHONY: check-system-zba
check-system-zba: $(BIN) tests/jit-zba.S tests/test-system-zba.py tests/jit_profile.py | $(OUT)
	$(Q)$(call system-asm-build,jit-zba,rv32i_zba_zicsr,-system,-DSYSTEM_MODE)
	$(Q)python3 tests/test-system-zba.py $(BIN) $(OUT)/jit-zba-system.bin \
	    $(T1C_REQUIRE_STATS)

EXPECTED_system-load-x0 = SYSTEM load x0 OK
.PHONY: check-system-load-x0 check-system-load-x0-bare
# Where T1C compiles CSR instructions, the bare kernel's CSR loop runs compiled.
check-system-load-x0-bare: SYSTEM_X0_COUNTERS = $(if $(filter 1,$(T1C_STATS)),$(if $(T1C_COMPILED_HELPERS),,--expect-csr-entries 2000000))
check-system-load-x0-bare: SYSTEM_X0_SUFFIX := -bare
check-system-load-x0-bare: SYSTEM_X0_FLAGS := -DLOAD_X0_BARE -DLOAD_X0_ITERATIONS=2000000
check-system-load-x0: SYSTEM_X0_FLAGS := -DLOAD_X0_ITERATIONS=1000000
check-system-load-x0 check-system-load-x0-bare: $(BIN) tests/system-load-x0.S tests/test-system-load-x0.py tests/jit_profile.py | $(OUT)
	$(Q)$(call system-asm-build,system-load-x0,rv32ia_zicsr,$(SYSTEM_X0_SUFFIX),$(SYSTEM_X0_FLAGS))
	$(Q)python3 tests/test-system-load-x0.py $(BIN) $(OUT)/system-load-x0$(SYSTEM_X0_SUFFIX).bin \
	    $(SYSTEM_X0_COUNTERS)

EXPECTED_system-mmu-cache = SYSTEM MMU cache OK
EXPECTED_system-trap-cycles = SYSTEM trap cycles OK
EXPECTED_system-interrupt-dispatch = SYSTEM interrupt dispatch OK
EXPECTED_system-wfi = SYSTEM WFI OK
EXPECTED_system-fence-stale-fetch = SYSTEM fence stale fetch OK
EXPECTED_system-shared-code = SYSTEM shared code OK
EXPECTED_system-fence-shared = SYSTEM fence shared OK
EXPECTED_system-interrupt-fault = SYSTEM interrupt fault OK
EXPECTED_system-trap-resume = SYSTEM trap resume OK
EXPECTED_system-jit-eviction = SYSTEM JIT eviction OK
EXPECTED_system-priv = SYSTEM privilege OK
EXPECTED_system-misalign-page = SYSTEM misaligned page crossing OK

$(eval $(call system-asm-check-target,system-mmu-cache,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-trap-cycles,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-interrupt-dispatch,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-interrupt-dispatch,rv32ia_zicsr,-indirect,-DINTERRUPT_INDIRECT))
$(eval $(call system-asm-check-target,system-interrupt-dispatch,rv32ia_zicsr,-long-handler,-DINTERRUPT_LONG_HANDLER -DINTERRUPT_INTERVAL=1 -DINTERRUPT_COUNT=8192))
$(eval $(call system-asm-check-target,system-trap-resume,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-wfi,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-fence-stale-fetch,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-shared-code,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-fence-shared,rv32ia_zicsr_zifencei))
$(eval $(call system-asm-check-target,system-interrupt-fault,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-interrupt-fault,rv32ia_zicsr,-switch,-DINTERRUPT_SWITCH))
# Diagnostics confirm that the AMO and CSR loops run compiled.
.PHONY: check-system-amo check-system-csr
check-system-amo: SYSTEM_HELPERS_EXPECTED := SYSTEM AMO OK
check-system-csr: SYSTEM_HELPERS_EXPECTED := SYSTEM CSR OK
check-system-amo check-system-csr: check-system-%: $(BIN) tests/system-%.S tests/test-system-helpers.py tests/jit_profile.py | $(OUT)
	$(Q)$(call system-asm-build,system-$*,rv32ia_zicsr)
	$(Q)python3 tests/test-system-helpers.py $(BIN) $(OUT)/system-$*.bin \
	    "$(SYSTEM_HELPERS_EXPECTED)" $(T1C_REQUIRE_STATS) $(T1C_COMPILED_HELPERS)
$(eval $(call system-asm-check-target,system-jit-eviction,rv32ia_zicsr_zifencei))
EXPECTED_system-native-retire = SYSTEM native retire OK
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-cold,-DRETIRE_WARM_ITERATIONS=1))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-store,-DRETIRE_STORE))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-mmio,-DRETIRE_STORE -DRETIRE_MMIO,ZSYSTEM native retire OK))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-fused,-DRETIRE_FUSED))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-sfence,-DRETIRE_SFENCE))
$(eval $(call system-asm-check-target,system-native-retire,rv32iac_zicsr_zifencei,-rvc,-DRETIRE_RVC))
$(eval $(call system-asm-check-target,system-native-retire,rv32iac_zicsr_zifencei,-rvc-store,-DRETIRE_RVC -DRETIRE_STORE))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-cycles,-DRETIRE_CYCLES))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-amo,-DRETIRE_AMO))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-inner,-DRETIRE_INNER))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-inner-store,-DRETIRE_INNER -DRETIRE_STORE))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-x0-mmio,-DRETIRE_INNER -DRETIRE_X0_MMIO,ZSYSTEM native retire OK))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-multi-load,-DRETIRE_MULTI_LOAD))
$(eval $(call system-asm-check-target,system-native-retire,rv32ia_zicsr_zifencei,-multi-store,-DRETIRE_MULTI_STORE -DRETIRE_STORE))
$(eval $(call system-asm-check-target,system-priv,rv32ia_zicsr))
$(eval $(call system-asm-check-target,system-misalign-page,rv32ia_zicsr,,,,-m))

define guest-check-target
check-$(1): $(BIN) tests/$(1).c
	$$(Q)$$(CROSS_COMPILE)gcc $$(GUEST_CFLAGS) -o $$(OUT)/$(1) tests/$(1).c
	$$(call check-test, , $$(OUT)/$(1), $(1), uniq,$$(EXPECTED_$(1)))
endef
$(foreach t,$(GUEST_CHECKS),$(eval $(call guest-check-target,$(t))))

check-trace-match: $(BIN) tests/trace-match.c src/trace_match.c src/trace_match.h | $(OUT)
	$(Q)$(CC) $(CFLAGS) -o $(OUT)/trace-match tests/trace-match.c \
	    src/trace_match.c $(LDFLAGS)
	$(Q)output="$$($(OUT)/trace-match)"; test "$$output" = "$(EXPECTED_trace_match)"

# Freestanding: no rv32 libc multilib is needed. Also runs in interpreter mode.
.PHONY: check-block-eviction
check-block-eviction: $(BIN) tests/block-eviction.c tests/block-eviction-start.S | $(OUT)
	$(Q)$(CROSS_COMPILE)gcc $(GUEST_CFLAGS) -nostdlib -static \
	    -fno-stack-protector -Wl,-e,_start -o $(OUT)/block-eviction \
	    tests/block-eviction-start.S tests/block-eviction.c
	$(call check-test, , $(OUT)/block-eviction, block-eviction, uniq,$(EXPECTED_block-eviction))

# Exercise base/destination aliases and signed offsets with and without RVC.
$(eval $(call guest-asm-check-target,jit-memory-address,rv32i))
$(eval $(call guest-asm-check-target,jit-compare,rv32i))
$(eval $(call guest-asm-check-target,jit-shift,rv32i))
$(eval $(call guest-asm-check-target,jit-scaled-add,rv32i))
$(eval $(call guest-asm-check-target,jit-bit-loop,rv32i))
$(eval $(call guest-asm-check-target,jit-bit-loop,rv32i_zicsr,-cycles,-DUSE_CYCLES))
$(eval $(call guest-asm-check-target,jit-bit-loop,rv32i_zicsr,-clear-cycles,-DUSE_CYCLES -DBIT_OP=2))
$(eval $(call guest-asm-check-target,jit-bit-loop,rv32i,-xor,-DBIT_OP=1))
$(eval $(call guest-asm-check-target,jit-bit-loop,rv32i,-clear,-DBIT_OP=2))
$(eval $(call guest-asm-check-target,jit-region-traps,rv32i_zicsr))
$(eval $(call guest-asm-check-target,jit-region-traps,rv32ic_zicsr,-rvc,-DUSE_RVC))
$(eval $(call guest-asm-check-target,jit-branch-successor,rv32i))
$(eval $(call guest-asm-check-target,jit-branch-successor,rv32i_zicsr,-cycles,-DCHECK_CYCLES))
$(eval $(call guest-asm-check-target,jit-branch-successor,rv32ic_zicsr,-rvc-cycles,-DUSE_RVC -DCHECK_CYCLES))
$(eval $(call guest-asm-check-target,jit-branch-successor,rv32ic,-rvc,-DUSE_RVC))
$(eval $(call guest-asm-check-target,jit-carry,rv32i))
$(eval $(call guest-asm-check-target,jit-direct-successor,rv32i))
$(eval $(call guest-asm-check-target,jit-direct-successor,rv32i_zicsr,-cycles,-DCHECK_CYCLES))
$(eval $(call guest-asm-check-target,jit-direct-successor,rv32ic_zicsr,-rvc-cycles,-DUSE_RVC -DCHECK_CYCLES))
$(eval $(call guest-asm-check-target,jit-direct-successor,rv32ic,-rvc,-DUSE_RVC))
$(eval $(call guest-asm-check-target,jit-direct-successor,rv32i_zicsr,-csr,-DUSE_CSR))
$(eval $(call guest-asm-check-target,jit-direct-successor,rv32ic_zicsr,-rvc-csr,-DUSE_RVC -DUSE_CSR))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32i,-region,-DREGION_BRANCH))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32im,-region-m,-DREGION_BRANCH -DUSE_MULDIV))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32i_zicsr,-region-csr,-DREGION_BRANCH -DUSE_CSR))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32im_zicsr,-region-m-csr,-DREGION_BRANCH -DUSE_MULDIV -DUSE_CSR))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32i))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32im,-m,-DUSE_MULDIV))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32i_zicsr,-csr,-DUSE_CSR))
$(eval $(call guest-asm-check-target,jit-spill-loop,rv32im_zicsr,-m-csr,-DUSE_MULDIV -DUSE_CSR))
$(eval $(call guest-asm-check-target,register-loop,rv32i))
$(eval $(call guest-asm-check-target,load-x0,rv32i))
$(eval $(call guest-asm-check-target,register-loop,rv32i_zicsr,-cycles,-DCHECK_CYCLES))
$(eval $(call guest-asm-check-target,loop-shapes,rv32i))
$(eval $(call guest-asm-check-target,loop-shapes,rv32ic,-rvc))
$(eval $(call guest-asm-check-target,loop-shapes,rv32i_zicsr,-csr,-DUSE_CSR))
$(eval $(call guest-asm-check-target,region-loop,rv32i))
$(eval $(call guest-asm-check-target,region-loop,rv32ic,-rvc))
$(eval $(call guest-asm-check-target,epc-align,rv32i_zicsr))

# The hash proves the loops are right, not that any compiled as a region loop.
ifeq ($(CONFIG_JIT)$(T1C_STATS),y1)
ifneq ($(CONFIG_SYSTEM),y)
REGION_LOOP_STATS = check-region-loop
ifeq ($(CONFIG_EXT_C)$(GUEST_ASM_C_WORKS),yy)
REGION_LOOP_STATS += check-region-loop-rvc
endif
.PHONY: check-region-loop-stats
check-region-loop-stats: $(REGION_LOOP_STATS) tests/test-region-loop-stats.py tests/jit_profile.py
	$(Q)for guest in $(patsubst check-%,$(OUT)/%,$(REGION_LOOP_STATS)); do \
	    python3 tests/test-region-loop-stats.py $(BIN) $$guest || exit 1; \
	done
endif
endif

# Zba under register pressure; diagnostics prove the loop ran compiled.
.PHONY: check-jit-spill-loop-zba check-jit-spill-loop-region-zba
check-jit-spill-loop-zba: SPILL_ZBA_SUFFIX := -zba
check-jit-spill-loop-region-zba: SPILL_ZBA_SUFFIX := -region-zba
check-jit-spill-loop-region-zba: SPILL_ZBA_FLAGS := -DREGION_BRANCH
check-jit-spill-loop-region-zba: SPILL_ZBA_ARGS := --blocks-per-iteration 2
check-jit-spill-loop-zba check-jit-spill-loop-region-zba: $(BIN) tests/jit-spill-loop.S tests/test-jit-spill-loop-zba.py tests/jit_profile.py | $(OUT)
	$(Q)$(call guest-asm-build,jit-spill-loop,rv32i_zba,$(SPILL_ZBA_SUFFIX),-DUSE_ZBA $(SPILL_ZBA_FLAGS))
	$(Q)python3 tests/test-jit-spill-loop-zba.py $(BIN) $(OUT)/jit-spill-loop$(SPILL_ZBA_SUFFIX) \
	    $(SPILL_ZBA_ARGS) $(T1C_REQUIRE_STATS)

.PHONY: check-jit-zba
check-jit-zba: $(BIN) tests/jit-zba.S tests/test-jit-zba.py tests/jit_profile.py | $(OUT)
	$(Q)$(call guest-asm-build,jit-zba,rv32i_zba)
	$(Q)python3 tests/test-jit-zba.py $(BIN) $(OUT)/jit-zba $(CROSS_COMPILE)nm \
	    $(if $(filter 1,$(T2C_ENABLED)),--aot $(LLVM_CONFIG))

.PHONY: check-jit-blocker-stats check-jit-blocker-stats-load check-jit-blocker-stats-store
check-jit-blocker-stats-load: BLOCKER_STATS_SUFFIX = -load
check-jit-blocker-stats-load: BLOCKER_STATS_FLAGS = -DSTATS_FUSED_HEAD=1
check-jit-blocker-stats-load: BLOCKER_STATS_HEAD = load
check-jit-blocker-stats-store: BLOCKER_STATS_SUFFIX = -store
check-jit-blocker-stats-store: BLOCKER_STATS_FLAGS = -DSTATS_FUSED_HEAD=2
check-jit-blocker-stats-store: BLOCKER_STATS_HEAD = store
check-jit-blocker-stats check-jit-blocker-stats-load check-jit-blocker-stats-store: $(BIN) tests/jit-blocker-stats.S tests/test-jit-blocker-stats.py tests/jit_profile.py | $(OUT)
	$(Q)$(call guest-asm-build,jit-blocker-stats,rv32ia,$(BLOCKER_STATS_SUFFIX),$(BLOCKER_STATS_FLAGS))
	$(Q)python3 tests/test-jit-blocker-stats.py $(BIN) $(OUT)/jit-blocker-stats$(BLOCKER_STATS_SUFFIX) \
	    $(if $(BLOCKER_STATS_HEAD),--fused-head $(BLOCKER_STATS_HEAD) $(if $(filter y,$(CONFIG_MOP_FUSION)),--expect-fusion))

.PHONY: check-t1c-compile-trace
check-t1c-compile-trace: $(BIN) tests/register-loop.S tests/test-t1c-compile-trace.py | $(OUT)
	$(Q)$(call guest-asm-build,register-loop,rv32i)
	$(Q)python3 tests/test-t1c-compile-trace.py $(BIN) $(OUT)/register-loop

.PHONY: check-t2c-load-x0
check-t2c-load-x0: $(BIN) tests/t2c-load-x0.S tests/test-t2c-load-x0.py tests/jit_profile.py | $(OUT)
	$(Q)$(call guest-asm-build,t2c-load-x0,rv32i,,-DLOAD_X0_ITERATIONS=1000000)
ifeq ($(T2C_ENABLED),1)
	$(Q)python3 tests/test-t2c-load-x0.py $(BIN) $(OUT)/t2c-load-x0 $(CROSS_COMPILE)nm \
	    --aot $(LLVM_CONFIG)
else
	$(call check-test, , $(OUT)/t2c-load-x0, t2c-load-x0, tail -n 1,tiered load into x0 OK)
endif

.PHONY: check-jit-loop-profile
check-jit-loop-profile: $(BIN) tests/jit-loop-profile.S tests/test-jit-loop-profile.py tests/jit_profile.py | $(OUT)
	$(Q)$(call guest-asm-build,jit-loop-profile,rv32i)
	$(Q)python3 tests/test-jit-loop-profile.py $(BIN) $(OUT)/jit-loop-profile $(CROSS_COMPILE)nm
$(eval $(call guest-asm-check-target,jit-memory-address,rv32ic,-rvc))

EXPECTED_rotate-zero = Zbb rotations OK
$(eval $(call guest-asm-check-target,rotate-zero,rv32i_zbb))
$(eval $(call guest-asm-check-target,lrsc,rv32ia))
.PHONY: check-amo-align
check-amo-align: $(BIN) tests/amo-align.S | $(OUT)
	$(Q)$(call guest-asm-build,amo-align,rv32ia_zicsr,,$(if $(filter y,$(CONFIG_SYSTEM)),-DSYSTEM_MODE))
	$(call check-test, , $(OUT)/amo-align, amo-align, tail -n 1,$(EXPECTED_amo-align))
	$(call check-test, -m, $(OUT)/amo-align, amo-align-relaxed, tail -n 1,$(EXPECTED_amo-align))
$(eval $(call guest-asm-check-target,misalign-page-fault,rv32i_zicsr))
$(eval $(call guest-asm-check-target,fused-page-fault,rv32i_zicsr))
$(eval $(call guest-asm-check-target,amo-page-fault,rv32ia_zicsr))
$(eval $(call guest-asm-check-target,jit-fencei,rv32i_zifencei))
$(eval $(call guest-asm-check-target,jit-fencei-rounds,rv32i_zifencei))
$(eval $(call guest-asm-check-target,jit-fencei-loop,rv32im_zifencei))
$(eval $(call guest-asm-check-target,user-fence-align,rv32i_zicsr_zifencei))
$(eval $(call guest-asm-check-target,user-fence-counter,rv32i_zicsr_zifencei))

# The program must stop at its first instruction page fault, reporting it and
# failing, instead of retrying the fetch forever.
.PHONY: check-insn-page-fault
check-insn-page-fault: $(BIN) tests/insn-page-fault.S | $(OUT)
	$(Q)$(call guest-asm-build,insn-page-fault,rv32i_zicsr)
	$(Q)$(PRINTF) "Running insn-page-fault ... "; \
	if output="$$($(BIN) $(OUT)/insn-page-fault 2>&1)"; then \
	    $(PRINTF) "Failed.\n"; exit 1; \
	elif ! echo "$$output" | grep -q "Instruction page fault"; then \
	    $(PRINTF) "Failed.\n"; exit 1; \
	fi; \
	$(call notice, [OK])
$(eval $(call guest-asm-check-target,jit-alu-alias,rv32i))
# Guard emission additionally requires JIT_INDIRECT_TARGETS, which is off in
# tiered builds; the program still covers history recording and chaining.
$(eval $(call guest-asm-check-target,jit-indirect-targets,rv32i))
$(eval $(call guest-asm-check-target,jit-identity-normalize,rv32im))
$(eval $(call guest-asm-check-target,jit-signed-div,rv32im))
$(eval $(call guest-asm-check-target,jit-cflw,rv32ifc))
$(eval $(call guest-asm-check-target,jit-mul,rv32im))
$(eval $(call guest-asm-check-target,jit-muldiv,rv32im))
$(eval $(call guest-asm-check-target,const-arith,rv32im))
$(eval $(call guest-asm-check-target,const-operand,rv32im))
$(eval $(call guest-asm-check-target,const-coperand,rv32ic))
$(eval $(call guest-asm-check-target,cjump-odd,rv32ic))
$(eval $(call guest-asm-check-target,const-shift,rv32i))
$(eval $(call guest-asm-check-target,jit-interp-diff,rv32im))
$(eval $(call guest-asm-check-target,jit-misalign,rv32i_zicsr))

# The same programs assembled with compressed encodings must agree, which is
# what exercises the compressed load/store generators. In jit-misalign, the
# misaligned bases in s0 and s1 turn the accesses through them into C.LW/C.SW.
$(eval $(call guest-asm-check-target,jit-interp-diff,rv32imc,-rvc))
$(eval $(call guest-asm-check-target,jit-misalign,rv32ic_zicsr,-rvc))
$(eval $(call guest-asm-check-target,jit-misalign,rv32i,-nocsr,-DNO_CSR))
$(eval $(call guest-asm-check-target,jit-misalign,rv32i_zicsr,-nohandler,-DNO_HANDLER))
$(eval $(call guest-asm-check-target,jit-cycles,rv32i_zicsr))
$(eval $(call guest-asm-check-target,jit-misalign,rv32ic,-nocsr-rvc,-DNO_CSR))

# Host checks and flat supervisor kernels do not require a user ELF loader.
CHECK_TARGETS := check-trace-match $(SYSTEM_ASM_CHECK_TARGETS)
ifeq ($(RUN_USER_ELF),y)
CHECK_TARGETS += check-hello $(GUEST_CHECK_TARGETS) \
	$(GUEST_ASM_CHECK_TARGETS) $(addprefix check-,$(CHECK_ELF_FILES))
endif
# The D smoke test uses the compressed double loads and stores and fcsr.
ifeq ($(CONFIG_EXT_D)$(CONFIG_EXT_C)$(CONFIG_Zicsr)$(RUN_USER_ELF),yyyy)
EXPECTED_rv32d_smoke = RV32D smoke OK
CHECK_TARGETS += check-rv32d-smoke

check-rv32d-smoke: $(BIN)
	$(Q)$(CROSS_COMPILE)gcc -march=rv32imafdc_zicsr -mabi=ilp32d -nostdlib \
	    -static -fno-pie -no-pie -Wl,-e,_start tests/rv32d-smoke.S \
	    -o $(OUT)/rv32d-smoke.elf
	$(call check-test, , $(OUT)/rv32d-smoke.elf, rv32d-smoke.elf, tail -n 1,$(EXPECTED_rv32d_smoke))
endif

# fp-rm-trap installs a machine-mode trap vector like rvv-trap; needs a
# user-mode emulator with F and Zicsr.  The probe is empty for RV32E (missing
# s8-s11) and when no cross toolchain is configured.
EXPECTED_fp-rm-trap = FP rounding trap OK
$(eval $(call guest-asm-check-target,fp-rm-trap,rv32imf_zicsr))
# The -d build adds the double-precision cases (guarded by __riscv_d), so it
# is probed with its own ISA string: accepting F does not imply accepting D.
$(eval $(call guest-asm-check-target,fp-rm-trap,rv32imfd_zicsr,-d))
ifneq ($(CONFIG_SYSTEM),y)
ifeq ($(CONFIG_EXT_F)$(CONFIG_Zicsr)$(GUEST_ASM_F_ZICSR_WORKS),yyy)
CHECK_TARGETS += check-fp-rm-trap
ifeq ($(CONFIG_EXT_D)$(GUEST_ASM_FD_ZICSR_WORKS),yy)
CHECK_TARGETS += check-fp-rm-trap-d
endif
endif
endif

ifeq ($(CONFIG_EXT_V)$(RUN_USER_ELF),yy)
# The smoke program asserts VLEN=128 (vlenb, VLMAX, whole-register sizes).
# Other widths are covered by rvv-vlen, which is built for the configured VLEN.
ifeq ($(VLEN),128)
EXPECTED_rvv_smoke = RVV smoke OK
CHECK_TARGETS += check-rvv-smoke

check-rvv-smoke: $(BIN)
	$(Q)$(CROSS_COMPILE)gcc -march=rv32imfv_zicsr -mabi=ilp32f -nostdlib -static \
	    tests/rvv-smoke.S -o $(OUT)/rvv-smoke.elf
	$(call check-test, , $(OUT)/rvv-smoke.elf, rvv-smoke.elf, tail -n 1,$(EXPECTED_rvv_smoke))

# Regression checks for behavior found wrong by differential testing. They
# also assume VLEN=128, and they read and write the vector CSRs.
ifeq ($(CONFIG_Zicsr),y)
EXPECTED_rvv_compliance = RVV compliance OK
CHECK_TARGETS += check-rvv-compliance

check-rvv-compliance: $(BIN)
	$(Q)$(CROSS_COMPILE)gcc -march=rv32imafdv_zicsr -mabi=ilp32d -nostdlib -static \
	    tests/rvv-compliance.S -o $(OUT)/rvv-compliance.elf
	$(call check-test, , $(OUT)/rvv-compliance.elf, rvv-compliance.elf, tail -n 1,$(EXPECTED_rvv_compliance))
endif
endif

# Like jit-misalign, rvv-trap installs a machine-mode trap vector, so it needs
# a user-mode emulator with Zicsr. The probe is empty for RV32E, whose missing
# s8-s11 the test uses, and when no cross toolchain is configured.
EXPECTED_rvv-trap = RVV trap OK
$(eval $(call guest-asm-check-target,rvv-trap,rv32imv_zicsr))
EXPECTED_rvv-vlen = RVV vlen OK
$(eval $(call guest-asm-check-target,rvv-vlen,rv32imv_zicsr,,-DVLEN=$(VLEN)))
ifneq ($(CONFIG_SYSTEM),y)
ifeq ($(CONFIG_Zicsr)$(GUEST_ASM_V_ZICSR_WORKS),yy)
CHECK_TARGETS += check-rvv-trap check-rvv-vlen
endif
endif
endif

# Host-side check of tools/deploy-webui.sh. It runs no emulator code, so it is
# kept out of check and run once by the emcc CI job instead.
.PHONY: check-deploy-webui
check-deploy-webui:
	$(Q)python3 tests/test-deploy-webui.py

check: $(CHECK_TARGETS)

# System tests
EXPECTED_aes_sha1 = 89169ec034bec1c6bb2c556b26728a736d350ca3  -
misalign: $(BIN) artifact
	$(call check-test, -m, $(OUT)/riscv32/uaes, uaes.elf, $(SHA1SUM),$(EXPECTED_aes_sha1))

EXPECTED_misalign = MISALIGNED INSTRUCTION FETCH TEST PASSED!
misalign-in-blk-emu: $(BIN)
	$(call check-test, , tests/system/alignment/misalign.elf, misalign.elf, tail -n 1,$(EXPECTED_misalign))

EXPECTED_mmu = Redirected page fault test passed!
mmu-test: $(BIN)
	$(call check-test, , tests/system/mmu/vm.elf, vm.elf, tail -n 1,$(EXPECTED_mmu))

.PHONY: tests run-test-cache run-test-block-edge run-test-map run-test-path \
	run-test-elf run-test-io run-test-decode run-test-set run-test-constopt
.PHONY: check $(CHECK_TARGETS) misalign misalign-in-blk-emu mmu-test

# This host-side backend fixture runs actual runtime-generated Wasm modules.
# It is opt-in so native make check does not require Emscripten or Node.js.
EMCC ?= emcc
# emsdk puts its root, which holds a node/ directory, on PATH; GNU make's own
# command lookup then fails with "node: Permission denied". Prefer the
# absolute path that emsdk_env exports.
NODE ?= $(or $(EMSDK_NODE),node)
# Generated modules use Wasm tail calls. Node releases before 20 (emsdk
# 3.1.51 bundles 16) enable them only with a flag that later ones reject.
JIT_WASM_NODE_FLAGS = $(shell $(NODE) --experimental-wasm-return-call -e 0 \
    >/dev/null 2>&1 && echo --experimental-wasm-return-call)
JIT_WASM_TEST_FLAGS = -std=gnu11 -O2 -Wall -Wextra -Werror \
    -include src/common.h -Isrc -DRV32_FEATURE_JIT=1 -DRV32_FEATURE_EXT_F=0 \
    -sALLOW_MEMORY_GROWTH=1 $(WASM_JIT_LINK_FLAGS)

# Build and run one fixture layout: $(1) is the output suffix, $(2) the
# feature flags that select it.
define jit-wasm-check
	$(Q)$(EMCC) $(JIT_WASM_TEST_FLAGS) $(2) \
	    tests/jit-wasm.c -o $(OUT)/test-jit-wasm$(1).js
	$(Q)$(NODE) $(JIT_WASM_NODE_FLAGS) $(OUT)/test-jit-wasm$(1).js
endef

.PHONY: check-jit-wasm
check-jit-wasm: | $(OUT)
	$(call jit-wasm-check,,-DRV32_FEATURE_EXT_C=1)
	$(call jit-wasm-check,-system,-DRV32_FEATURE_EXT_C=0 \
	    -DRV32_FEATURE_SYSTEM=1 -DRV32_FEATURE_ELF_LOADER=1)
	$(call jit-wasm-check,-shared,-DRV32_FEATURE_EXT_C=1 -pthread \
	    -Wno-pthreads-mem-growth)
	$(call jit-wasm-check,-mmu,-DRV32_FEATURE_EXT_C=1 \
	    -DRV32_FEATURE_SYSTEM=1 -DRV32_FEATURE_ELF_LOADER=0)
	$(call jit-wasm-check,-profile,-DRV32_FEATURE_EXT_C=1 -DJIT_WASM_PROFILE)

# AOT needs a complete collect/compile/replay cycle in addition to host checks.
# AOT_TEST_FLAGS passes extra options, such as --native-pgo, to test-aot.py.
ifeq ($(T2C_ENABLED)$(RUN_USER_ELF),1y)
.PHONY: check-aot
check-aot: $(BIN)
	$(Q)python3 tests/test-aot-tools.py --llvm-config $(LLVM_CONFIG)
	$(Q)python3 tests/test-aot.py --emulator $(BIN) \
	    --cc $(CROSS_COMPILE)gcc --llvm-config $(LLVM_CONFIG) $(AOT_TEST_FLAGS)
# The guest programs use RV32IMC, Zicsr, and FENCE.I.
ifeq ($(CONFIG_EXT_M)$(CONFIG_EXT_C)$(CONFIG_Zicsr)$(CONFIG_Zifencei)$(GUEST_ASM_MC_WORKS),yyyyy)
check: check-aot
endif
endif

ifeq ($(T2C_ENABLED)$(CONFIG_SYSTEM),1y)
ifneq ($(CONFIG_ELF_LOADER),y)
.PHONY: check-system-aot
check-system-aot: $(BIN)
	$(Q)python3 tests/test-aot-tools.py --llvm-config $(LLVM_CONFIG)
	$(Q)python3 tests/test-system-aot.py --emulator $(BIN) \
	    --cc $(CROSS_COMPILE)gcc --objcopy $(CROSS_COMPILE)objcopy \
	    $(if $(filter y,$(CONFIG_EXT_C)),--rvc,) \
	    --llvm-config $(LLVM_CONFIG)
# The guest programs use atomics, CSRs, and FENCE.I.
ifeq ($(CONFIG_EXT_A)$(CONFIG_Zicsr)$(CONFIG_Zifencei)$(GUEST_ASM_A_ZICSR_WORKS),yyyy)
check: check-system-aot
endif
endif
endif

# A JAL or JALR to a halfword target traps at the jump without writing rd, in
# the interpreter, T1C and T2C alike. Set JUMP_MISALIGN_REFERENCE to an
# interpreter build to compare against it as well.
ifeq ($(CONFIG_Zicsr)$(GUEST_ASM_ZICSR_WORKS),yy)
ifneq ($(CONFIG_EXT_C),y)
ifneq ($(CONFIG_SYSTEM),y)
.PHONY: check-user-jump-misalign-engines
check-user-jump-misalign-engines: $(BIN) tests/jump-misalign-state.S tests/test-jump-misalign-engines.py tests/jit_profile.py
	$(Q)python3 tests/test-jump-misalign-engines.py --emulator $(BIN) \
	    --cc $(CROSS_COMPILE)gcc --nm $(CROSS_COMPILE)nm \
	    $(if $(JUMP_MISALIGN_REFERENCE),--reference $(JUMP_MISALIGN_REFERENCE)) \
	    $(if $(filter 1,$(T2C_ENABLED)),--aot $(LLVM_CONFIG))
check: check-user-jump-misalign-engines
endif
endif
endif

# Without the C extension, a taken branch, JAL or JALR to a halfword target
# traps, so T1C must not translate or decode the target.
ifeq ($(CONFIG_JIT)$(CONFIG_Zicsr)$(GUEST_ASM_ZICSR_WORKS),yyy)
ifneq ($(CONFIG_EXT_C),y)
ifneq ($(CONFIG_SYSTEM),y)
.PHONY: check-user-jit-branch-misalign
check-user-jit-branch-misalign: $(BIN) tests/jit-branch-misalign-user.S tests/test-jit-branch-misalign-user.py tests/jit-jump-misalign-user.S tests/test-jit-jump-misalign-user.py tests/jit-branch-region-misalign-user.S tests/test-jit-branch-region-misalign-user.py tests/jit_profile.py
	$(Q)python3 tests/test-jit-branch-misalign-user.py --emulator $(BIN) \
	    --cc $(CROSS_COMPILE)gcc --nm $(CROSS_COMPILE)nm $(T1C_REQUIRE_STATS) \
	    $(if $(filter 1,$(T2C_ENABLED)),--aot $(LLVM_CONFIG))
	$(Q)python3 tests/test-jit-jump-misalign-user.py --emulator $(BIN) \
	    --cc $(CROSS_COMPILE)gcc $(T1C_REQUIRE_STATS)
	$(Q)python3 tests/test-jit-branch-region-misalign-user.py \
	    --emulator $(BIN) --cc $(CROSS_COMPILE)gcc \
	    --nm $(CROSS_COMPILE)nm $(T1C_REQUIRE_STATS)
check: check-user-jit-branch-misalign
endif
ifeq ($(CONFIG_SYSTEM),y)
ifneq ($(CONFIG_ELF_LOADER),y)
ifneq ($(shell command -v $(CROSS_COMPILE)objcopy 2>/dev/null),)
.PHONY: check-system-jit-branch-misalign
check-system-jit-branch-misalign: $(BIN) tests/system-jit-branch-misalign.S tests/system-jit-jal-misalign.S tests/jit-system-jalr.S tests/test-system-jit-misalign.py tests/jit_profile.py
	$(Q)for case in branch jal jalr; do \
	    python3 tests/test-system-jit-misalign.py $$case \
	        --emulator $(BIN) --cc $(CROSS_COMPILE)gcc \
	        --objcopy $(CROSS_COMPILE)objcopy $(T1C_REQUIRE_STATS) || exit 1; \
	done
check: check-system-jit-branch-misalign
endif
endif
endif
endif
endif

endif # _MK_TESTS_INCLUDED
