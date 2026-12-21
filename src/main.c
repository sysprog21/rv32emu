/*
 * rv32emu is freely redistributable under the MIT License. See the file
 * "LICENSE" for information on usage and redistribution of this file.
 */

#include <assert.h>
#include <inttypes.h>
#include <libgen.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__EMSCRIPTEN__)
#include "em_runtime.h"
#endif

#include "elf.h"
#include "io.h"
#include "riscv.h"
#include "utils.h"

#if RV32_HAS(VIRTIO_NET)
#include "devices/netdev.h"
#endif

/* enable program trace mode */
#if !RV32_HAS(SYSTEM_MMIO)
static bool opt_trace = false;
#endif

#if RV32_HAS(GDBSTUB)
/* enable program gdbstub mode */
static bool opt_gdbstub = false;
#endif

/* dump registers as JSON */
static bool opt_dump_regs = false;
static char *registers_out_file;

/* RISC-V arch-test */
static bool opt_arch_test = false;
static char *signature_out_file;

/* Quiet outputs */
static bool opt_quiet_outputs = false;

/* target executable */
static char *opt_prog_name;

#if RV32_HAS(T2C)
static const char *opt_aot_collect, *opt_aot_library;
#endif

/* target argc and argv */
static int prog_argc;
static char **prog_args;
static const char *optstr = "tgqmhpd:a:k:i:b:x:C:A:s:B:";
static int opt_cycle_per_step;
static unsigned opt_cache_bits;

/* enable misaligned memory access */
static bool opt_misaligned = false;

/* dump profiling data */
static bool opt_prof_data = false;
static char *prof_out_file;

#if RV32_HAS(SYSTEM_MMIO)
/* Linux kernel data */
static char *opt_kernel_img;
static char *opt_rootfs_img;
static char *opt_bootargs;
/* FIXME: handle overflow */
#define VBLK_DEV_MAX 100
static char *opt_virtio_blk_img[VBLK_DEV_MAX];
static int opt_virtio_blk_idx = 0;

/* enable virtio-rng, virtio-net, virtio-snd device */
static bool opt_virtio_rng = false;
#if RV32_HAS(VIRTIO_NET)
static char *opt_virtio_net_backend;
#endif
#if RV32_HAS(VIRTIO_SND)
static bool opt_virtio_snd = false;
#endif
#endif

static void reset_getopt_state(void)
{
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || \
    defined(__OpenBSD__) || defined(__DragonFly__)
    optreset = 1;
    optind = 1;
#else
    optind = 0;
#endif
    optarg = NULL;
    optopt = 0;
}

static void reset_runtime_options(void)
{
#if !RV32_HAS(SYSTEM_MMIO)
    opt_trace = false;
#endif
#if RV32_HAS(GDBSTUB)
    opt_gdbstub = false;
#endif
    opt_dump_regs = false;
    registers_out_file = NULL;
    opt_arch_test = false;
    signature_out_file = NULL;
    opt_quiet_outputs = false;
    opt_prog_name = NULL;
#if RV32_HAS(T2C)
    opt_aot_collect = opt_aot_library = NULL;
#endif
    prog_argc = 0;
    prog_args = NULL;
    opt_cycle_per_step = 0;
    opt_cache_bits = 0;
    opt_misaligned = false;
    opt_prof_data = false;
    free(prof_out_file);
    prof_out_file = NULL;
#if RV32_HAS(SYSTEM_MMIO)
    opt_kernel_img = NULL;
    opt_rootfs_img = NULL;
    opt_bootargs = NULL;
    memset(opt_virtio_blk_img, 0, sizeof(opt_virtio_blk_img));
    opt_virtio_blk_idx = 0;
    opt_virtio_rng = false;
#if RV32_HAS(VIRTIO_NET)
    opt_virtio_net_backend = NULL;
#endif
#if RV32_HAS(VIRTIO_SND)
    opt_virtio_snd = false;
#endif
#endif

    reset_getopt_state();
    rv_log_set_quiet(false);
}

static void print_usage(const char *filename)
{
    rv_log_error(
        "\nRV32I[MAFC] Emulator which loads an ELF file to execute.\n"
        "Usage: %s [options] [filename] [arguments]\n"
        "Options:\n"
#if !RV32_HAS(SYSTEM_MMIO)
        "  -t : print executable trace\n"
#endif
#if RV32_HAS(GDBSTUB)
        "  -g : allow remote GDB connections (as gdbstub)\n"
#endif
#if RV32_HAS(SYSTEM_MMIO)
        "  -k <image> : use <image> as kernel image\n"
#if RV32_HAS(ROOTFS_EXT4)
        "  -x vblk:<image>[,readonly][,rootfs]: use "
        "<image> as virtio-blk disk image (default to read-write).\n"
        "The 'rootfs' attribute marks the image as the ext4 rootfs and can "
        "only be specified once\n"
        "This option can be specified multiple times for multiple block "
        "devices\n"
#else /* initrd */
        "  -i <image> : use <image> as rootfs\n"
        "  -x vblk:<image>[,readonly]: use "
        "<image> as virtio-blk disk image "
        "(default read and write). This option may be specified "
        "multiple times for multiple block devices\n"
#endif
        "  -x vrng : enable virtio-rng device\n"
#if RV32_HAS(VIRTIO_SND)
        "  -x vsnd : enable virtio-snd device\n"
#endif
#if RV32_HAS(VIRTIO_NET)
        "  -x vnet:<backend>: use <backend> as virtio-net backend "
        "interface (supported backend:"
#if RV32EMU_NET_HAS_TAP
        " tap"
#endif
#if RV32EMU_NET_HAS_SLIRP
        " user"
#endif
#if RV32EMU_NET_HAS_VMNET
        " vmnet"
#endif
        ")\n"
#endif
        "  -b <bootargs> : use customized <bootargs> for the kernel\n"
#endif
        "  -d [filename]: dump registers as JSON to the "
        "given file or `-` (STDOUT)\n"
        "  -q : Suppress outputs other than `dump-registers`\n"
        "  -a [filename] : dump signature to the given file, "
        "required by arch-test test\n"
#if RV32_HAS(T2C)
        "  -C <directory> : collect T2C bitcode after execution\n"
        "  -A <library> : load an offline-compiled T2C artifact\n"
#endif
        "  -s <instructions> : instruction budget per dispatch step\n"
        "  -B <bits> : translated block cache capacity as a power of two\n"
        "  -m : enable misaligned memory access\n"
        "  -p : generate profiling data\n"
        "  -h : show this message",
        filename);
}

#if RV32_HAS(VIRTIO_NET)
static bool virtio_net_backend_supported(const char *backend)
{
#if RV32EMU_NET_HAS_TAP
    if (!strcmp(backend, "tap"))
        return true;
#endif
#if RV32EMU_NET_HAS_SLIRP
    if (!strcmp(backend, "user"))
        return true;
#endif
#if RV32EMU_NET_HAS_VMNET
    if (!strcmp(backend, "vmnet"))
        return true;
#endif

    return false;
}
#endif

static bool parse_args(int argc, char **args)
{
    int opt;

    while ((opt = getopt(argc, args, optstr)) != -1) {
        switch (opt) {
        case 's':
        case 'B': {
            char *end;
            long value = strtol(optarg, &end, 10);
            if (!*optarg || *end || value < 1 ||
                value > (opt == 'B' ? 20 : 1000000)) {
                rv_log_error("Invalid -%c value: %s", opt, optarg);
                return false;
            }
            if (opt == 's')
                opt_cycle_per_step = (int) value;
            else
                opt_cache_bits = (unsigned) value;
            break;
        }
#if RV32_HAS(T2C)
        case 'C':
            opt_aot_collect = optarg;
            break;
        case 'A':
            opt_aot_library = optarg;
            break;
#endif
#if !RV32_HAS(SYSTEM_MMIO)
        case 't':
            opt_trace = true;
            break;
#endif
#if RV32_HAS(GDBSTUB)
        case 'g':
            opt_gdbstub = true;
            break;
#endif
#if RV32_HAS(SYSTEM_MMIO)
        case 'k':
            opt_kernel_img = optarg;
            break;
#if !RV32_HAS(ROOTFS_EXT4)
        case 'i':
            opt_rootfs_img = optarg;
            break;
#endif
        case 'b':
            opt_bootargs = optarg;
            break;
        case 'x':
            if (!strncmp("vblk:", optarg, 5)) {
                if (opt_virtio_blk_idx >= VBLK_DEV_MAX) {
                    rv_log_error(
                        "Too many virtio-blk devices. Maximum is %d.\n",
                        VBLK_DEV_MAX);
                    return false;
                }
                opt_virtio_blk_img[opt_virtio_blk_idx++] =
                    optarg + 5; /* strlen("vblk:") */
#if RV32_HAS(VIRTIO_NET)
            } else if (!strncmp("vnet:", optarg, 5)) {
                if (!optarg[5]) {
                    rv_log_error("Missing virtio-net backend interface.\n");
                    return false;
                }
                if (opt_virtio_net_backend) {
                    rv_log_error("only one virtio-net device is supported");
                    return false;
                }
                opt_virtio_net_backend = optarg + 5; /* strlen("vnet:") */
                if (!virtio_net_backend_supported(opt_virtio_net_backend)) {
                    rv_log_error("unsupported virtio-net backend: %s",
                                 opt_virtio_net_backend);
                    return false;
                }
#endif
            } else if (!strcmp("vrng", optarg)) {
                opt_virtio_rng = true;
#if RV32_HAS(VIRTIO_SND)
            } else if (!strcmp("vsnd", optarg)) {
                opt_virtio_snd = true;
#endif
            } else {
                return false;
            }
            break;
#endif
        case 'q':
            opt_quiet_outputs = true;
            break;
        case 'h':
            return false;
        case 'm':
            opt_misaligned = true;
            break;
        case 'p':
            opt_prof_data = true;
            break;
        case 'd':
            opt_dump_regs = true;
            registers_out_file = optarg;
            break;
        case 'a':
            opt_arch_test = true;
            signature_out_file = optarg;
            break;
        default:
            return false;
        }
    }

    /* optind points to the first non-option string, so it should indicate the
     * target program. Counting from it also handles attached option
     * arguments such as -d/dev/null.
     */
    prog_argc = argc - optind;
#if !RV32_HAS(SYSTEM_MMIO)
    /* User mode needs a program to load. */
    if (prog_argc < 1)
        return false;
#endif
    prog_args = &args[optind];
    opt_prog_name = prog_args[0];

    if (opt_prof_data) {
        /* Write the report beside the emulator binary. Take the directory
         * with dirname() rather than trimming a fixed strlen("rv32emu") from
         * argv[0]: that only lands correctly when the binary is invoked under
         * exactly that name, and silently builds a spliced path otherwise.
         * A relative directory needs no working-directory prefix, since it
         * already resolves against the same one fopen() will use.
         *
         * Both dirname() and the XPG basename() may write through their
         * argument, so hand each one a copy. opt_prog_name in particular is
         * still needed intact to open the ELF.
         */
        const char *prog_name = opt_prog_name;
#if RV32_HAS(SYSTEM_MMIO)
        /* A kernel run has no program argument; name the report after the
         * kernel image instead.
         */
        if (!prog_name)
            prog_name = opt_kernel_img;
#endif
        if (!prog_name) {
            rv_log_error("Profiling needs a program or kernel image to name");
            return false;
        }
        char emu_path[PATH_MAX], prog_path[PATH_MAX];
        snprintf(emu_path, sizeof(emu_path), "%s", args[0]);
        snprintf(prog_path, sizeof(prog_path), "%s", prog_name);

        const char *emu_dir = dirname(emu_path);
        const char *prog_basename = basename(prog_path);

        size_t total_len = strlen(emu_dir) + 1 + strlen(prog_basename) + 5 + 1;
        prof_out_file = malloc(total_len);
        if (!prof_out_file) {
            rv_log_error("Failed to allocate profiling output filename");
            return false;
        }

        snprintf(prof_out_file, total_len, "%s/%s.prof", emu_dir,
                 prog_basename);
    }
    return true;
}

static bool dump_test_signature(const char UNUSED *prog_name)
{
    elf_t *elf = elf_new();
    assert(elf);
    if (!elf_open(elf, prog_name)) {
        rv_log_fatal("elf_open() failed: %s", prog_name);
        elf_delete(elf);
        return false;
    }

    uint32_t start = 0, end = 0;
    const struct Elf32_Sym *sym;
    FILE *f = fopen(signature_out_file, "w");
    if (!f) {
        rv_log_fatal("Cannot open signature output file: %s",
                     signature_out_file);
        elf_delete(elf);
        return false;
    }

    /* use the entire .data section as a fallback */
    elf_get_data_section_range(elf, &start, &end);

    /* try and access the exact signature range */
    if ((sym = elf_get_symbol(elf, "begin_signature")))
        start = sym->st_value;
    if ((sym = elf_get_symbol(elf, "end_signature")))
        end = sym->st_value;

    /* dump it word by word */
    for (uint32_t addr = start; addr < end; addr += 4)
        fprintf(f, "%08x\n", memory_read_w(addr));

    /* A failed write or close leaves the signature incomplete. */
    bool written = !ferror(f);
    if (fclose(f) != 0)
        written = false;
    elf_delete(elf);
    return written;
}

/* CYCLE_PER_STEP shall be defined on different runtime */
#ifndef CYCLE_PER_STEP
#if RV32_HAS_PACKED_TAIL || RV32_HAS(SYSTEM)
/* Packed user mode has no interrupt or browser-yield boundary, and its JIT
 * builds profile every block T1 can compile in rv_step(). A larger slice
 * amortizes rv_step() and lets learned branch edges remain in the tail-call
 * chain longer without changing retired guest cycles. System chains end at
 * the slice or the next timer deadline, so the slice bounds only the latency
 * of other interrupts, and a 100-cycle slice broke hot chains too often.
 */
#define CYCLE_PER_STEP 1000
#else
#define CYCLE_PER_STEP 100
#endif
#endif
/* MEM_SIZE (in bytes) comes from the Makefile; the make variables are in MiB:
 * - SYSTEM mode, kernel boot: make MEM_SIZE=<MiB>, default 512 MiB
 * - User mode, and SYSTEM mode with the ELF loader:
 *   make USER_MEM_SIZE=<MiB>, default 4 GiB
 * - Emscripten: EMCC_SYSTEM_MEM_SIZE (512 MiB) for any SYSTEM build, ELF
 *   loader included, or EMCC_USER_MEM_SIZE (256 MiB) otherwise, both in
 *   mk/system.mk; mk/wasm.mk sizes -sINITIAL_MEMORY from them. The device
 *   tree is sized from MEM_SIZE, so the build rejects an Emscripten kernel
 *   build whose MEM_SIZE differs from EMCC_SYSTEM_MEM_SIZE.
 * With demand paging, physical memory is allocated only when accessed.
 * The definition below applies only to builds that bypass the Makefile.
 */
#ifndef MEM_SIZE
#define MEM_SIZE (256ULL * 1024 * 1024) /* 256 MiB */
#endif
#define STACK_SIZE 0x1000       /* 4096 */
#define ARGS_OFFSET_SIZE 0x1000 /* 4096 */

/* To use rv_halt function in wasm, we have to expose RISC-V instance(rv),
 * but we can add a layer to not expose the instance and make rv_halt
 * callable. A small trade-off is that declaring instance as a global
 * variable. rv_halt is useful when cancelling the main loop of wasm,
 * see rv_step in emulate.c for more detail
 */
riscv_t *rv;
#ifdef __EMSCRIPTEN__
static bool rv_stop_requested;

void indirect_rv_halt(void)
{
    if (rv) {
        rv_stop_requested = true;
        rv_halt(rv);
    }
}

int indirect_rv_alive(void)
{
    return rv != NULL;
}

void indirect_rv_cleanup(void)
{
    if (rv) {
        rv_delete(rv);
        rv = NULL;
    }
#if RV32_HAS(SYSTEM_MMIO)
    u8250_reset_input_buffer();
#endif
    rv_stop_requested = false;
}

int indirect_rv_stop_requested(void)
{
    return rv_stop_requested;
}
#endif

int main(int argc, char **args)
{
    reset_runtime_options();

    if (argc == 1 || !parse_args(argc, args)) {
        print_usage(args[0]);
        return 1;
    }

    int run_flag = 0;
#if !RV32_HAS(SYSTEM_MMIO)
    run_flag |= opt_trace;
#endif
#if RV32_HAS(GDBSTUB)
    run_flag |= opt_gdbstub << 1;
#endif
    run_flag |= opt_prof_data << 2;

    vm_attr_t attr = {
        .mem_size = MEM_SIZE,
        .stack_size = STACK_SIZE,
        .args_offset_size = ARGS_OFFSET_SIZE,
        .argc = prog_argc,
        .argv = prog_args,
        .log_level = LOG_WARN,
        .run_flag = run_flag,
        .profile_output_file = prof_out_file,
        .cycle_per_step = CYCLE_PER_STEP,
        .allow_misalign = opt_misaligned,
        .fd_stdin = STDIN_FILENO,
        .fd_stdout = STDOUT_FILENO,
        .fd_stderr = STDERR_FILENO,
    };
#if RV32_HAS(SYSTEM_MMIO)
    attr.data.system.kernel = opt_kernel_img;
    attr.data.system.initrd = opt_rootfs_img;
    attr.data.system.bootargs = opt_bootargs;
    attr.data.system.vrng_enabled = opt_virtio_rng;
#if RV32_HAS(VIRTIO_NET)
    attr.data.system.vnet_backend = opt_virtio_net_backend;
#endif
#if RV32_HAS(VIRTIO_SND)
    attr.data.system.vsnd_enabled = opt_virtio_snd;
#endif
    if (opt_virtio_blk_idx) {
        attr.data.system.vblk_device = opt_virtio_blk_img;
        attr.data.system.vblk_device_cnt = opt_virtio_blk_idx;
    } else {
        attr.data.system.vblk_device = NULL;
    }
#else
    attr.data.user.elf_program = opt_prog_name;
#endif
#if RV32_HAS(T2C)
    attr.aot_collect = opt_aot_collect;
    attr.aot_library = opt_aot_library;
#endif

    if (opt_cycle_per_step)
        attr.cycle_per_step = opt_cycle_per_step;
    attr.block_cache_bits = opt_cache_bits;

    /* enable or disable the logging outputs */
    rv_log_set_quiet(opt_quiet_outputs);

    /* create the RISC-V runtime */
    rv = rv_create(&attr);
    if (!rv) {
        rv_log_fatal("Unable to create riscv emulator");
        attr.exit_code = 1;
        goto end;
    }
    rv_log_info("RISC-V emulator is created and ready to run");

#if RV32_HAS(ARCH_TEST)
    /* Extract tohost/fromhost addresses for arch-test mode */
    if (opt_arch_test && opt_prog_name) {
        elf_t *elf = elf_new();
        if (elf && elf_open(elf, opt_prog_name)) {
            const struct Elf32_Sym *sym;
            if ((sym = elf_get_symbol(elf, "tohost"))) {
                rv_set_tohost_addr(rv, sym->st_value);
                rv_log_info("Found tohost at 0x%08x", sym->st_value);
            }
            if ((sym = elf_get_symbol(elf, "fromhost"))) {
                rv_set_fromhost_addr(rv, sym->st_value);
                rv_log_info("Found fromhost at 0x%08x", sym->st_value);
            }
        }
        elf_delete(elf);
    }
#endif

#if defined(__EMSCRIPTEN__)
    rv_stop_requested = false;
    disable_run_button();
#endif

    rv_run(rv);

    /* dump registers as JSON */
    if (opt_dump_regs)
        dump_registers(rv, registers_out_file);

    /* dump test result in test mode */
    if (opt_arch_test && !dump_test_signature(opt_prog_name))
        attr.exit_code = EXIT_FAILURE;

    /* finalize the RISC-V runtime */
    rv_delete(rv);
    /*
     * Other translation units cannot update the pointer, update it here
     * to prevent multiple atexit()'s callback be called.
     */
    rv = NULL;
    uint64_t mem_usage = memory_get_usage();
    rv_log_info("Peak memory usage: %" PRIu64 " KB (%" PRIu64 " MB)",
                mem_usage / 1024, mem_usage / (1024 * 1024));
    rv_log_info("RISC-V emulator is destroyed");

end:
    free(prof_out_file);
    prof_out_file = NULL;
    return attr.exit_code;
}
