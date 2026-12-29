# Peripherals for system emulation
#
# Provides device emulation for running the Linux kernel.

ifndef _MK_SYSTEM_INCLUDED
_MK_SYSTEM_INCLUDED := 1

# Memory Size Utilities (used by all modes)
MiB = 1024*1024
compute_size = $(shell echo "obase=16; ibase=10; $(1)*$(MiB)" | bc)

# Emscripten guest RAM, in MiB. mk/wasm.mk derives -DMEM_SIZE and
# -sINITIAL_MEMORY from these; kernel boot also checks REAL_MEM_SIZE against
# the SYSTEM value below.
EMCC_SYSTEM_MEM_SIZE := 512
EMCC_USER_MEM_SIZE := 256
# Without mmap, memory_new() refuses a guest arena above 512 MiB.
ifeq ("$(CC_IS_EMCC)", "1")
$(foreach v,EMCC_SYSTEM_MEM_SIZE EMCC_USER_MEM_SIZE,$(if $(filter-out 0,$(shell [ "$($(v))" -ge 1 ] 2>/dev/null && [ "$($(v))" -le 512 ]; echo $$?)),$(error $(v)=$($(v)) MiB is outside 1-512 MiB, the limit memory_new() enforces without mmap)))
endif

# Set below when SYSTEM mode boots a kernel (no ELF loader); override ignores
# any command-line or environment value.
override SYSTEM_KERNEL_BOOT :=

# System Mode Configuration

ifeq ($(CONFIG_SYSTEM),y)

CFLAGS += -Isrc/dtc/libfdt
LIBFDT_HACK := $(shell git submodule update --init src/dtc 2>/dev/null)

DEV_SRC := src/devices
DEV_OUT := $(OUT)/devices

DTC ?= dtc
BUILD_DTB := $(OUT)/minimal.dtb

# Device Tree compilation
$(BUILD_DTB): $(DEV_SRC)/minimal.dts $(EFFECTIVE_CONFIG_STAMP) | $(OUT)
	$(VECHO) " DTC\t$@\n"
	$(Q)$(CC) -nostdinc -E -P -x assembler-with-cpp -undef $(CFLAGS_dt) $< | $(DTC) - > $@

# Native compiler for build tools (emcc generates wasm, need native for tools)
NATIVE_CC := $(shell which gcc 2>/dev/null || which clang 2>/dev/null)

BIN_TO_C := $(OUT)/bin2c
$(BIN_TO_C): tools/bin2c.c | $(OUT)
ifeq ("$(CC_IS_EMCC)", "1")
	$(Q)$(NATIVE_CC) -Wall -o $@ $^
else
	$(Q)$(CC) -Wall -o $@ $^
endif

BUILD_DTB2C := src/minimal_dtb.h
$(BUILD_DTB2C): $(BIN_TO_C) $(BUILD_DTB) $(EFFECTIVE_CONFIG_STAMP)
	$(VECHO) "  BIN2C\t$@\n"
	$(Q)$(BIN_TO_C) $(BUILD_DTB) > $@

# riscv.c includes the generated minimal_dtb.h when booting a kernel, so make
# the dependency explicit for clean parallel builds.
ifneq ($(CONFIG_ELF_LOADER),y)
$(OUT)/riscv.o: $(BUILD_DTB2C)
endif

# Device object compilation
$(DEV_OUT):
	$(Q)mkdir -p $@

$(DEV_OUT)/%.o: $(DEV_SRC)/%.c $(EFFECTIVE_CONFIG_STAMP) | $(DEV_OUT)
	$(VECHO) "  CC\t$@\n"
	$(Q)$(CC) -o $@ $(CFLAGS) $(CFLAGS_emcc) -c -MMD -MP -MF $@.d $<

DEV_OBJS_ALL := $(patsubst $(DEV_SRC)/%.c, $(DEV_OUT)/%.o, $(wildcard $(DEV_SRC)/*.c))
DEV_OBJS := $(DEV_OBJS_ALL)
# VirtIO networking is optional. Exclude all network-related objects unless
# kernel system emulation is active and at least one host backend is enabled.
#
# slirp.o is needed only by the user-mode backend.
# netdev-vmnet.o is needed only by the macOS vmnet backend.
ifneq ($(VIRTIO_NET_BUILD_ENABLED),y)
DEV_OBJS := $(filter-out \
    $(DEV_OUT)/virtio-net.o \
    $(DEV_OUT)/netdev.o \
    $(DEV_OUT)/slirp.o \
    $(DEV_OUT)/netdev-vmnet.o, \
    $(DEV_OBJS))
else
ifneq ($(VIRTIO_NET_USER_BUILD_ENABLED),y)
DEV_OBJS := $(filter-out $(DEV_OUT)/slirp.o, $(DEV_OBJS))
endif

ifneq ($(VIRTIO_NET_VMNET_BUILD_ENABLED),y)
DEV_OBJS := $(filter-out $(DEV_OUT)/netdev-vmnet.o, $(DEV_OBJS))
endif
endif

# VirtIO sound is available only for native kernel system emulation.
ifneq ($(SYSTEM_MMIO),1)
DEV_OBJS := $(filter-out $(DEV_OUT)/virtio-snd.o, $(DEV_OBJS))
else ifeq ($(CC_IS_EMCC),1)
DEV_OBJS := $(filter-out $(DEV_OUT)/virtio-snd.o, $(DEV_OBJS))
else ifneq ($(call has,VIRTIO_SND),1)
DEV_OBJS := $(filter-out $(DEV_OUT)/virtio-snd.o, $(DEV_OBJS))
endif

# Enable Goldfish RTC peripheral
ifneq ($(CONFIG_GOLDFISH_RTC),y)
DEV_OBJS := $(filter-out $(DEV_OUT)/rtc.o, $(DEV_OBJS))
endif
deps := $(DEV_OBJS:%.o=%.o.d)
DEV_DEPS_ALL := $(DEV_OBJS_ALL:%.o=%.o.d)

OBJS_EXT += system.o
OBJS_EXT += dtc/libfdt/fdt.o dtc/libfdt/fdt_ro.o dtc/libfdt/fdt_rw.o dtc/libfdt/fdt_wip.o

# Memory Layout Configuration

# Memory configuration for kernel mode (ELF_LOADER=n)
ifneq ($(CONFIG_ELF_LOADER),y)
override SYSTEM_KERNEL_BOOT := y

MEM_START ?= 0
# On Emscripten, EMCC_SYSTEM_MEM_SIZE sets both the guest RAM and the device tree.
ifeq ("$(CC_IS_EMCC)", "1")
MEM_SIZE ?= $(EMCC_SYSTEM_MEM_SIZE)
else
MEM_SIZE ?= 512
endif
DTB_SIZE ?= 1

ifneq ($(CONFIG_ROOTFS_EXT4),y)
# Auto-detect INITRD_SIZE from actual rootfs.cpio if available
INITRD_FILE := $(OUT)/linux-image/rootfs.cpio
ifneq ($(wildcard $(INITRD_FILE)),)
    INITRD_ACTUAL_BYTES := $(shell stat -f%z $(INITRD_FILE) 2>/dev/null || stat -c%s $(INITRD_FILE) 2>/dev/null)
    ifneq ($(INITRD_ACTUAL_BYTES),)
        INITRD_SIZE ?= $(shell echo "$$(( ($(INITRD_ACTUAL_BYTES) / 1048576) + 2 ))")
    else
        INITRD_SIZE ?= 32
    endif
else
    INITRD_SIZE ?= 32
endif
endif


REAL_MEM_SIZE = $(call compute_size, $(MEM_SIZE))
# The device tree below is derived from REAL_MEM_SIZE, so on Emscripten it
# must match the guest RAM set by EMCC_SYSTEM_MEM_SIZE above. MEM_SIZE
# defaults to that, so this only fires when MEM_SIZE is set explicitly.
ifeq ("$(CC_IS_EMCC)", "1")
EMCC_SYSTEM_REAL_MEM_SIZE := $(call compute_size, $(EMCC_SYSTEM_MEM_SIZE))
ifneq ($(strip $(REAL_MEM_SIZE)),$(EMCC_SYSTEM_REAL_MEM_SIZE))
$(error Device tree RAM is 0x$(strip $(REAL_MEM_SIZE)) (MEM_SIZE=$(MEM_SIZE) MiB), but Emscripten guest RAM is 0x$(EMCC_SYSTEM_REAL_MEM_SIZE) (EMCC_SYSTEM_MEM_SIZE=$(EMCC_SYSTEM_MEM_SIZE) MiB); leave MEM_SIZE unset and use EMCC_SYSTEM_MEM_SIZE to resize both)
endif
endif
REAL_DTB_SIZE = $(call compute_size, $(DTB_SIZE))
ifneq ($(CONFIG_ROOTFS_EXT4),y)
REAL_INITRD_SIZE = $(call compute_size, $(INITRD_SIZE))
endif

ifneq ($(CONFIG_ROOTFS_EXT4),y)
CFLAGS_dt += -DMEM_START=0x$(MEM_START) \
             -DMEM_END=0x$(shell echo "obase=16; ibase=16; $(MEM_START)+$(REAL_MEM_SIZE)" | bc) \
             -DINITRD_START=0x$(shell echo "obase=16; ibase=16; \
                              $(REAL_MEM_SIZE) - $(call compute_size, ($(INITRD_SIZE)+$(DTB_SIZE)))" | bc) \
             -DINITRD_END=0x$(shell echo "obase=16; ibase=16; \
                            $(REAL_MEM_SIZE) - $(call compute_size, $(DTB_SIZE)) - 1" | bc)
else
# Use dummy INITRD_START/END to fool the DTC, so libfdt can remove the linux,initrd_start/end dynamically
CFLAGS_dt += -DMEM_START=0x$(MEM_START) \
             -DMEM_END=0x$(shell echo "obase=16; ibase=16; $(MEM_START)+$(REAL_MEM_SIZE)" | bc) \
             -DINITRD_START=0x0 \
             -DINITRD_END=0x0
endif

# Advertise the B extensions the emulator is built with, so the guest kernel
# enables its Zba/Zbb/Zbc fast paths. Zbkb is not implemented and never listed.
DT_RISCV_ISA := rv32ima$(if $(filter y,$(CONFIG_Zba)),_zba)$(if $(filter y,$(CONFIG_Zbb)),_zbb)$(if $(filter y,$(CONFIG_Zbc)),_zbc)$(if $(filter y,$(CONFIG_Zbs)),_zbs)
CFLAGS_dt += -DRISCV_ISA='"$(DT_RISCV_ISA)"'

ifneq ($(CONFIG_ROOTFS_EXT4),y)
CFLAGS += -DDTB_SIZE=0x$(REAL_DTB_SIZE) -DINITRD_SIZE=0x$(REAL_INITRD_SIZE)
else
CFLAGS += -DDTB_SIZE=0x$(REAL_DTB_SIZE)
endif

endif

# System Target

LINUX_IMAGE_DIR := linux-image

ifeq ($(CONFIG_ROOTFS_EXT4),y)
system_action := ($(BIN) -k $(OUT)/$(LINUX_IMAGE_DIR)/Image -x vblk:$(OUT)/$(LINUX_IMAGE_DIR)/rootfs.ext4,rootfs)
else
system_action := ($(BIN) -k $(OUT)/$(LINUX_IMAGE_DIR)/Image -i $(OUT)/$(LINUX_IMAGE_DIR)/rootfs.cpio)
endif
system_deps += artifact $(BUILD_DTB) $(BUILD_DTB2C) $(BIN)

system: $(system_deps)
	$(system_action)

.PHONY: system

endif

# Native guest RAM (the MEM_SIZE C macro). Emscripten builds take it from
# mk/wasm.mk instead, sized together with -sINITIAL_MEMORY.
ifneq ("$(CC_IS_EMCC)", "1")
ifeq ($(SYSTEM_KERNEL_BOOT),y)
CFLAGS += -DMEM_SIZE=0x$(REAL_MEM_SIZE)
else
# User mode and the ELF loader: 4 GiB virtual address space
USER_MEM_SIZE ?= 4096
CFLAGS += -DMEM_SIZE=0x$(call compute_size, $(USER_MEM_SIZE))ULL
endif
endif

# Dynamic link zlib
ifeq ($(CONFIG_LINK_ZLIB),y)
    LDFLAGS += -lz
endif

endif # _MK_SYSTEM_INCLUDED
