/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <limits.h>
#include <rv32emu.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* RV32E passes syscall numbers in t0; other builds use a7. */
#ifdef API_TEST_RV32E
#define SYSCALL_REG 5
#define REGISTER_COUNT 16
#else
#define SYSCALL_REG 17
#define REGISTER_COUNT 32
#endif

static void put32(unsigned char *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = value >> (8 * i);
}

/* A tiny RV32 ELF requiring no cross compiler or private headers. */
static void make_guest(const char *path)
{
    unsigned char elf[100] = {0};
    memcpy(elf, "\177ELF\1\1\1", 7);
    elf[16] = 2;   /* ET_EXEC */
    elf[18] = 243; /* EM_RISCV */
    put32(elf + 20, 1);
    put32(elf + 24, 0x1000);
    put32(elf + 28, 52);
    elf[40] = 52;
    elf[42] = 32;
    elf[44] = 1;
    put32(elf + 52, 1); /* PT_LOAD */
    put32(elf + 56, 84);
    put32(elf + 60, 0x1000);
    put32(elf + 64, 0x1000);
    put32(elf + 68, 16);
    put32(elf + 72, 16);
    put32(elf + 76, 5);
    put32(elf + 80, 4);
    put32(elf + 84, 0x00700513);                      /* li a0, 7 */
    put32(elf + 88, 0x05d00013 | (SYSCALL_REG << 7)); /* li syscall reg, 93 */
    put32(elf + 92, 0x00000073);                      /* ecall */
    put32(elf + 96, 0x0000006f);                      /* j . */
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(elf, 1, sizeof(elf), f) == sizeof(elf));
    assert(!fclose(f));
}

/* All checks use the installed-header contract, never private structures. */
static void test_invalid_options(const char *path)
{
    rv32emu_options_t options;
    rv32emu_t *emu = NULL;
    rv32emu_options_init(NULL);
    rv32emu_options_init(&options);
    assert(options.memory_size == (64U << 20));
    assert(!options.argc && !options.argv && !options.host_syscalls);
    const uint64_t bad_sizes[] = {0, 16383, 16385, UINT64_C(0x100000001)};
    for (unsigned i = 0; i < sizeof(bad_sizes) / sizeof(*bad_sizes); i++) {
        options.memory_size = bad_sizes[i];
        assert(rv32emu_create(path, &options, &emu) ==
               RV32EMU_INVALID_ARGUMENT);
        assert(!emu);
    }
    rv32emu_options_init(&options);
    options.argc = -1;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_INVALID_ARGUMENT);
    options.argc = 129;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_INVALID_ARGUMENT);
    options.argc = 1;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_INVALID_ARGUMENT);
    const char *args[] = {NULL};
    options.argv = args;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_INVALID_ARGUMENT);
    char oversized[2049];
    memset(oversized, 'a', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = 0;
    args[0] = oversized;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_create("", NULL, &emu) == RV32EMU_INVALID_ARGUMENT);
    for (int status = RV32EMU_OK; status <= RV32EMU_SYSCALL; status++) {
        const char *message = rv32emu_status_string((rv32emu_status_t) status);
        assert(message && *message && strcmp(message, "unknown status"));
    }
    assert(!strcmp(rv32emu_status_string((rv32emu_status_t) 999),
                   "unknown status"));
}

static void test_argument_limits(const char *path)
{
    rv32emu_options_t options;
    rv32emu_options_init(&options);
    options.memory_size = 16384;
    const char *args[128];
    for (unsigned i = 0; i < 128; i++)
        args[i] = "";
    options.argc = 128;
    options.argv = args;
    rv32emu_t *emu = NULL;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    rv32emu_destroy(emu);
    char maximum[2048];
    memset(maximum, 'a', sizeof(maximum) - 1);
    maximum[sizeof(maximum) - 1] = 0;
    args[0] = maximum;
    options.argc = 1;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    rv32emu_destroy(emu);
    options.argc = 2; /* Each terminating NUL counts toward the byte limit. */
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_INVALID_ARGUMENT);
    assert(!emu);
}

static uint32_t read_word(rv32emu_t *emu, uint32_t address)
{
    unsigned char bytes[4];
    assert(rv32emu_read_memory(emu, address, bytes, sizeof(bytes)) ==
           RV32EMU_OK);
    return bytes[0] | (uint32_t) bytes[1] << 8 | (uint32_t) bytes[2] << 16 |
           (uint32_t) bytes[3] << 24;
}

static void test_access_errors(rv32emu_t *emu)
{
    uint32_t value = 0x12345678;
    int code = -1;
    assert(rv32emu_get_reg(NULL, 0, &value) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_get_reg(emu, 0, NULL) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_get_reg(emu, UINT_MAX, &value) == RV32EMU_INVALID_ARGUMENT);
    assert(value == 0x12345678);
    assert(rv32emu_set_reg(NULL, 0, 0) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_set_reg(emu, UINT_MAX, 0) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_get_pc(NULL, &value) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_get_pc(emu, NULL) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_set_pc(NULL, 0) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_halt(NULL) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_halt_with_code(NULL, 1) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_exit_code(NULL, &code) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_exit_code(emu, NULL) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_step(emu, UINT32_MAX) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_read_memory(NULL, 0, &value, 4) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_write_memory(NULL, 0, &value, 4) ==
           RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_read_memory(emu, 0, NULL, 1) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_write_memory(emu, 0, NULL, 1) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_read_memory(emu, 0, &value, SIZE_MAX) ==
           RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_write_memory(emu, 0, &value, SIZE_MAX) ==
           RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_write_memory(emu, 16384, NULL, 0) == RV32EMU_OK);
    assert(rv32emu_read_memory(emu, 16385, NULL, 0) ==
           RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_write_memory(emu, 16385, NULL, 0) ==
           RV32EMU_INVALID_ARGUMENT);
    unsigned char sentinel[] = {0x5a, 0xa5};
    assert(rv32emu_write_memory(emu, 16383, sentinel, 1) == RV32EMU_OK);
    assert(rv32emu_write_memory(emu, 16383, sentinel + 1, 2) ==
           RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_read_memory(emu, 16383, sentinel, 2) ==
           RV32EMU_INVALID_ARGUMENT);
    assert(sentinel[0] == 0x5a && sentinel[1] == 0xa5);
    sentinel[0] = 0;
    assert(rv32emu_read_memory(emu, 16383, sentinel, 1) == RV32EMU_OK);
    assert(sentinel[0] ==
           0x5a); /* Failed write did not alter the valid prefix. */
}

#define ADDI(rd, rs1, imm) \
    ((uint32_t) (imm) << 20 | (rs1) << 15 | (rd) << 7 | 0x13)
#define LW(rd, rs1) ((uint32_t) (rs1) << 15 | 2 << 12 | (rd) << 7 | 0x03)
#define LR_W(rd, rs1) (0x1000202fU | (uint32_t) (rs1) << 15 | (rd) << 7)
#define SC_W(rd, rs1, rs2) \
    (0x1800202fU | (uint32_t) (rs2) << 20 | (uint32_t) (rs1) << 15 | (rd) << 7)
#define SW(rs2, rs1) ((uint32_t) (rs2) << 20 | (rs1) << 15 | 2 << 12 | 0x23)
#define ECALL 0x00000073U
#define FENCE_I 0x0000100fU
#define JAL_RA_8 0x008000efU
#define J_BACK_16 0xff1ff06fU
#define RET 0x00008067U

enum { SYS_WRITE = 64, SYS_EXIT = 93, SYS_SDL_DRAW_FRAME = 0xBEEF };
enum { GUEST_CODE = 0x1000, GUEST_DATA = 0x2000 };
enum { JIT_THRESHOLD = 4096, HOT_LOOP_STOPS = 4 * JIT_THRESHOLD };

static uint32_t get_reg(rv32emu_t *emu, unsigned reg)
{
    uint32_t value;
    assert(rv32emu_get_reg(emu, reg, &value) == RV32EMU_OK);
    return value;
}

static uint32_t get_pc(rv32emu_t *emu)
{
    uint32_t value;
    assert(rv32emu_get_pc(emu, &value) == RV32EMU_OK);
    return value;
}

static rv32emu_status_t write_word(rv32emu_t *emu,
                                   uint32_t address,
                                   uint32_t value)
{
    unsigned char bytes[4];
    put32(bytes, value);
    return rv32emu_write_memory(emu, address, bytes, sizeof(bytes));
}

#ifdef API_TEST_ZIFENCEI
/* The guest patches its first instruction; the host sends it back there. */
static void test_set_pc_keeps_pending_fence_i(const char *path)
{
    const uint32_t code[] = {ADDI(11, 0, 5), SW(13, 12), FENCE_I};
    rv32emu_options_t options;
    rv32emu_options_init(&options);
    options.memory_size = 16384;
    rv32emu_t *emu = NULL;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    for (unsigned i = 0; i < 3; i++)
        assert(write_word(emu, GUEST_CODE + 4 * i, code[i]) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 12, GUEST_CODE) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 13, ADDI(11, 0, 9)) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_OK && get_reg(emu, 11) == 5);
    assert(rv32emu_set_pc(emu, GUEST_CODE) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_OK && get_reg(emu, 11) == 9);
    rv32emu_destroy(emu);
}
#endif

static rv32emu_t *create_host_guest(const char *path,
                                    const uint32_t *code,
                                    unsigned count)
{
    rv32emu_options_t options;
    rv32emu_options_init(&options);
    options.memory_size = 16384;
    options.host_syscalls = true;
    rv32emu_t *emu = NULL;
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    for (unsigned i = 0; i < count; i++)
        assert(write_word(emu, GUEST_CODE + 4 * i, code[i]) == RV32EMU_OK);
    return emu;
}

static void run_to_syscall(rv32emu_t *emu, uint32_t budget)
{
    rv32emu_status_t status;
    unsigned slices = 0;
    while ((status = rv32emu_step(emu, budget)) == RV32EMU_OK)
        assert(++slices < 8);
    assert(status == RV32EMU_SYSCALL);
}

enum { LOOP_LENGTH = 5, LOOP_STOP_PC = GUEST_CODE + 16 };

/* Each pass adds 1 to a0, loads the word at a2 into a1, and calls write(). */
static const uint32_t plain_ecall_loop[LOOP_LENGTH] = {
    ADDI(SYSCALL_REG, 0, SYS_WRITE),
    ADDI(10, 10, 1),
    LW(11, 12),
    ECALL,
    J_BACK_16,
};
/* LI next to ECALL is the pair fuse6 targets. optimize_constant() currently
 * rewrites the LI first, so this runs unfused until that order changes.
 */
static const uint32_t li_ecall_loop[LOOP_LENGTH] = {
    ADDI(10, 10, 1), LW(11, 12), ADDI(SYSCALL_REG, 0, SYS_WRITE),
    ECALL,           J_BACK_16,
};

static rv32emu_t *create_loop_guest(const char *path, const uint32_t *loop)
{
    rv32emu_t *emu = create_host_guest(path, loop, LOOP_LENGTH);
    assert(rv32emu_set_reg(emu, 10, 0) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 12, GUEST_DATA) == RV32EMU_OK);
    return emu;
}

static void test_budget_of_one_reports_ecall(const char *path)
{
    const uint32_t code[] = {ECALL};
    rv32emu_t *emu = create_host_guest(path, code, 1);
    assert(rv32emu_step(emu, 1) == RV32EMU_SYSCALL);
    rv32emu_destroy(emu);
}

static void test_registers_and_pc_at_stop(const char *path)
{
    rv32emu_t *emu = create_loop_guest(path, plain_ecall_loop);
    int code = -1;
    run_to_syscall(emu, 1000);
    assert(get_pc(emu) == LOOP_STOP_PC);
    assert(get_reg(emu, SYSCALL_REG) == SYS_WRITE);
    assert(get_reg(emu, 10) == 1 && get_reg(emu, 12) == GUEST_DATA);
    assert(rv32emu_exit_code(emu, &code) == RV32EMU_INVALID_STATE);
    rv32emu_destroy(emu);
}

static void test_repeated_stops_return_host_result(const char *path)
{
    rv32emu_t *emu = create_loop_guest(path, plain_ecall_loop);
    run_to_syscall(emu, 1000);
    for (uint32_t result = 10; result < 50; result += 10) {
        assert(rv32emu_set_reg(emu, 10, result) == RV32EMU_OK);
        run_to_syscall(emu, 1000);
        assert(get_reg(emu, 10) == result + 1);
    }
    rv32emu_destroy(emu);
}

static void test_write_allowed_at_stop_only(const char *path)
{
    rv32emu_t *emu = create_loop_guest(path, plain_ecall_loop);
    /* Written before the first step, so it needs no FENCE.I. */
    assert(write_word(emu, GUEST_CODE + 4 * LOOP_LENGTH, 0x0000006fU) ==
           RV32EMU_OK); /* j . */
    run_to_syscall(emu, 1000);
    assert(write_word(emu, GUEST_DATA, 42) == RV32EMU_OK);
    /* A slice that cannot reach an ECALL, whatever the block layout. */
    assert(rv32emu_set_pc(emu, GUEST_CODE + 4 * LOOP_LENGTH) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_OK);
    assert(write_word(emu, GUEST_DATA, 43) == RV32EMU_INVALID_STATE);
    assert(rv32emu_set_pc(emu, LOOP_STOP_PC) == RV32EMU_OK);
    run_to_syscall(emu, 1000);
    assert(get_reg(emu, 11) == 42);
    rv32emu_destroy(emu);
}

static void test_halt_at_stop(const char *path)
{
    rv32emu_t *emu = create_loop_guest(path, plain_ecall_loop);
    int code = -1;
    run_to_syscall(emu, 1000);
    assert(rv32emu_halt(emu) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_HALTED);
    assert(write_word(emu, GUEST_DATA, 1) == RV32EMU_INVALID_STATE);
    assert(rv32emu_exit_code(emu, &code) == RV32EMU_OK && code == 0);
    rv32emu_destroy(emu);
}

static void test_hot_loop_stops_every_time(const char *path,
                                           const uint32_t *loop)
{
    rv32emu_t *emu = create_loop_guest(path, loop);
    run_to_syscall(emu, 1000);
    for (uint32_t i = 0; i < HOT_LOOP_STOPS; i++) {
        assert(get_pc(emu) == LOOP_STOP_PC);
        assert(get_reg(emu, SYSCALL_REG) == SYS_WRITE);
        assert(get_reg(emu, 10) == i + 1);
        assert(write_word(emu, GUEST_DATA, i) == RV32EMU_OK);
        run_to_syscall(emu, (i & 1) ? 1 : 1000);
        assert(get_reg(emu, 11) == i);
    }
    rv32emu_destroy(emu);
}

static void test_exit_and_sdl_calls_reach_host(const char *path)
{
    rv32emu_t *emu = create_host_guest(path, NULL, 0);
    int code = -1;
    run_to_syscall(emu, 100);
    assert(get_reg(emu, SYSCALL_REG) == SYS_EXIT && get_reg(emu, 10) == 7);
    const uint32_t after_ecall = get_pc(emu);

    assert(rv32emu_set_reg(emu, SYSCALL_REG, SYS_SDL_DRAW_FRAME) == RV32EMU_OK);
    assert(rv32emu_set_pc(emu, after_ecall - 4) == RV32EMU_OK);
    assert(write_word(emu, GUEST_DATA, 1) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_SYSCALL);
    assert(get_reg(emu, SYSCALL_REG) == SYS_SDL_DRAW_FRAME);
    assert(get_pc(emu) == after_ecall);

    assert(rv32emu_halt_with_code(emu, 42) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_HALTED);
    assert(write_word(emu, GUEST_DATA, 1) == RV32EMU_INVALID_STATE);
    assert(rv32emu_halt_with_code(emu, 1) == RV32EMU_INVALID_STATE);
    assert(rv32emu_halt(emu) == RV32EMU_OK);
    assert(rv32emu_exit_code(emu, &code) == RV32EMU_OK && code == 42);
    rv32emu_destroy(emu);
}

#ifdef API_TEST_EXT_A
static void test_syscall_clears_reservation(const char *path)
{
    const uint32_t code[] = {LR_W(11, 12), ECALL, SC_W(13, 12, 11), ECALL};
    rv32emu_t *emu = create_host_guest(path, code, 4);
    assert(write_word(emu, GUEST_DATA, 7) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 12, GUEST_DATA) == RV32EMU_OK);
    run_to_syscall(emu, 100);
    /* Not a memory write: only the ECALL can have dropped the reservation. */
    assert(rv32emu_set_reg(emu, 11, 8) == RV32EMU_OK);
    run_to_syscall(emu, 100);
    assert(get_pc(emu) == GUEST_CODE + 16 && get_reg(emu, 13) == 1);
    assert(read_word(emu, GUEST_DATA) == 7);
    rv32emu_destroy(emu);
}
#endif

#ifdef API_TEST_ZIFENCEI
static void test_fence_i_runs_code_written_at_syscall(const char *path)
{
    const uint32_t code[] = {FENCE_I, JAL_RA_8, ECALL, ADDI(11, 0, 5), RET};
    rv32emu_t *emu = create_host_guest(path, code, 5);
    for (uint32_t i = 0; i < HOT_LOOP_STOPS; i++) {
        run_to_syscall(emu, 100);
        assert(get_reg(emu, 11) == 5);
        assert(rv32emu_set_pc(emu, GUEST_CODE + 4) == RV32EMU_OK);
    }
    run_to_syscall(emu, 100);
    assert(write_word(emu, GUEST_CODE + 12, ADDI(11, 0, 9)) == RV32EMU_OK);
    assert(rv32emu_set_pc(emu, GUEST_CODE) == RV32EMU_OK);
    run_to_syscall(emu, 100);
    assert(get_reg(emu, 11) == 9);
    rv32emu_destroy(emu);
}
#endif

static void test_host_syscalls(const char *path)
{
    test_budget_of_one_reports_ecall(path);
    test_registers_and_pc_at_stop(path);
    test_repeated_stops_return_host_result(path);
    test_write_allowed_at_stop_only(path);
    test_halt_at_stop(path);
    test_hot_loop_stops_every_time(path, plain_ecall_loop);
    test_hot_loop_stops_every_time(path, li_ecall_loop);
    test_exit_and_sdl_calls_reach_host(path);
#ifdef API_TEST_EXT_A
    test_syscall_clears_reservation(path);
#endif
#ifdef API_TEST_ZIFENCEI
    test_fence_i_runs_code_written_at_syscall(path);
#endif
}

#ifdef API_TEST_SDL
#include <SDL.h>

static Uint32 guest_window_id;

static int SDLCALL watch_window(void *host, SDL_Event *event)
{
    if (event->type == SDL_WINDOWEVENT &&
        event->window.windowID != SDL_GetWindowID(host))
        guest_window_id = event->window.windowID;
    return 1;
}

static void guest_syscall(rv32emu_t *emu,
                          uint32_t nr,
                          uint32_t a0,
                          uint32_t a1,
                          uint32_t a2)
{
    assert(rv32emu_set_reg(emu, SYSCALL_REG, nr) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 10, a0) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 11, a1) == RV32EMU_OK);
    assert(rv32emu_set_reg(emu, 12, a2) == RV32EMU_OK);
    assert(rv32emu_set_pc(emu, 0x1008) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1) == RV32EMU_OK);
}

static void test_sdl_lifecycle(const char *path)
{
    assert(!SDL_setenv("SDL_VIDEODRIVER", "dummy", 1));
    assert(!SDL_setenv("SDL_AUDIODRIVER", "dummy", 1));
    assert(SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software"));
    Uint32 flags = SDL_INIT_VIDEO | SDL_INIT_AUDIO;
    assert(!SDL_InitSubSystem(flags));
    SDL_Window *host = SDL_CreateWindow("host", 0, 0, 8, 8, 0);
    assert(host);
    Uint32 host_id = SDL_GetWindowID(host);
    SDL_AddEventWatch(watch_window, host);

    /* First destroy a guest with deferred work but no SDL resources. Then
     * advance both ring cursors and verify each replacement starts at zero.
     */
    for (unsigned pass = 0; pass < 4; pass++) {
        rv32emu_t *emu = NULL;
        assert(rv32emu_create(path, NULL, &emu) == RV32EMU_OK);
        unsigned char submission[24] = {0};
        put32(submission, 1); /* WINDOW_TITLE_SUBMISSION */
        put32(submission + 4, 0x3000);
        put32(submission + 8, 5);
        put32(submission + 12, 1);
        put32(submission + 16, 0x3010);
        put32(submission + 20, 5);
        /* Two event slots of 20 bytes each precede submissions. */
        assert(rv32emu_write_memory(emu, 0x2028, submission,
                                    sizeof(submission)) == RV32EMU_OK);
        assert(rv32emu_write_memory(emu, 0x3000, "fresh", 5) == RV32EMU_OK);
        assert(rv32emu_write_memory(emu, 0x3010, "stale", 5) == RV32EMU_OK);
        guest_syscall(emu, 0xC0DE, 0x2000, 2, 0x2100);
        guest_syscall(emu, 0xFEED, pass ? 1 : 2, 0, 0);
        if (pass) {
            guest_syscall(emu, 0xBEEF, 0x4000, 8, 8);
            SDL_Window *guest = SDL_GetWindowFromID(guest_window_id);
            assert(guest && guest != host);
            assert(!strcmp(SDL_GetWindowTitle(guest), "fresh"));
            SDL_Event key = {0};
            key.type = SDL_KEYDOWN;
            key.key.windowID = guest_window_id;
            key.key.state = SDL_PRESSED;
            key.key.keysym.sym = SDLK_a;
            assert(SDL_PushEvent(&key) == 1);
            guest_syscall(emu, 0xBEEF, 0x4000, 8, 8);
            assert(read_word(emu, 0x2100) == 1);
            assert(read_word(emu, 0x2004) == SDLK_a);
        }
        rv32emu_destroy(emu);
        if (pass)
            assert(!SDL_GetWindowFromID(guest_window_id));
        assert(SDL_WasInit(flags) == flags);
        assert(SDL_GetWindowFromID(host_id) == host);
        assert(!strcmp(SDL_GetWindowTitle(host), "host"));
    }
    /* Audio-only guests also acquire their own subsystem reference, even
     * when the host already initialized audio. Repeated init is harmless.
     */
    for (unsigned pass = 0; pass < 2; pass++) {
        rv32emu_t *emu = NULL;
        assert(rv32emu_create(path, NULL, &emu) == RV32EMU_OK);
        guest_syscall(emu, 0xBABE, 0, 0, 0);
        guest_syscall(emu, 0xBABE, 0, 0, 0);
        guest_syscall(emu, 0xBABE, 1, 0, 0);
        guest_syscall(emu, 0xBABE, 0, 0, 0);
        rv32emu_destroy(emu);
        assert(SDL_WasInit(flags) == flags);
        assert(SDL_GetWindowFromID(host_id) == host);
    }
    SDL_DelEventWatch(watch_window, host);
    SDL_DestroyWindow(host);
    SDL_QuitSubSystem(flags);
    assert(!SDL_WasInit(flags));
}
#endif

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *path = argv[1];
    rv32emu_t *emu = NULL, *second = NULL;
    rv32emu_options_t options;
    rv32emu_options_init(&options);
    options.memory_size = 16384;
    assert(rv32emu_create(NULL, NULL, &emu) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_create(path, NULL, NULL) == RV32EMU_INVALID_ARGUMENT);
    assert(rv32emu_step(NULL, 1) == RV32EMU_INVALID_ARGUMENT);
    rv32emu_destroy(NULL);
    /* An existing non-ELF file must fail without terminating this process. */
    FILE *bad = fopen(path, "wb");
    assert(bad);
    assert(fputs("not an ELF", bad) >= 0);
    assert(!fclose(bad));
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_CREATE_FAILED);
    assert(!emu);
    assert(!remove(path));
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_CREATE_FAILED);
    make_guest(path);
    test_invalid_options(path);
    test_argument_limits(path);
    char greeting[] = "hello";
    const char *args[] = {"guest", greeting};
    options.argc = 2;
    options.argv = args;
    for (int repeat = 0; repeat < 3; repeat++) {
        assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
        greeting[0] = 'X'; /* Creation must copy arguments into guest RAM. */
        assert(rv32emu_create(path, &options, &second) == RV32EMU_BUSY);
        assert(!second);
        test_access_errors(emu);
        uint32_t value, sp;
        assert(rv32emu_get_pc(emu, &value) == RV32EMU_OK && value == 0x1000);
        assert(rv32emu_set_pc(emu, 1) == RV32EMU_INVALID_ARGUMENT);
        assert(rv32emu_set_reg(emu, 0, 42) == RV32EMU_OK);
        assert(rv32emu_get_reg(emu, 0, &value) == RV32EMU_OK && !value);
        assert(rv32emu_get_reg(emu, 32, &value) == RV32EMU_INVALID_ARGUMENT);
        assert(rv32emu_get_reg(emu, REGISTER_COUNT, &value) ==
               RV32EMU_INVALID_ARGUMENT);
        assert(rv32emu_set_reg(emu, REGISTER_COUNT, 1) ==
               RV32EMU_INVALID_ARGUMENT);
        assert(rv32emu_set_reg(emu, REGISTER_COUNT - 1, 42) == RV32EMU_OK);
        assert(rv32emu_get_reg(emu, REGISTER_COUNT - 1, &value) == RV32EMU_OK &&
               value == 42);
        assert(rv32emu_set_reg(emu, 10, 123) == RV32EMU_OK);
        assert(rv32emu_get_reg(emu, 10, &value) == RV32EMU_OK && value == 123);
        assert(rv32emu_get_reg(emu, 2, &sp) == RV32EMU_OK);
        unsigned char data[12];
        assert(read_word(emu, sp) == 2); /* argc */
        uint32_t arg0 = read_word(emu, sp + 4);
        assert(rv32emu_read_memory(emu, arg0, data, 6) == RV32EMU_OK);
        assert(!memcmp(data, "guest", 6));
        assert((sp & 15) == 0);
        assert(read_word(emu, sp + 12) == 0); /* argv[argc] */
        uint32_t arg1 = read_word(emu, sp + 8);
        assert(rv32emu_read_memory(emu, arg1, data, 6) == RV32EMU_OK);
        assert(!memcmp(data, "hello", 6));
        greeting[0] = 'h';
        assert(rv32emu_write_memory(emu, 0x2000, "data", 5) == RV32EMU_OK);
        assert(rv32emu_read_memory(emu, 0x2000, data, 5) == RV32EMU_OK);
        assert(!memcmp(data, "data", 5));
        assert(rv32emu_read_memory(emu, 16384, NULL, 0) == RV32EMU_OK);
        assert(rv32emu_read_memory(emu, UINT32_MAX, data, 12) ==
               RV32EMU_INVALID_ARGUMENT);
        assert(rv32emu_write_memory(emu, 16383, "xx", 2) ==
               RV32EMU_INVALID_ARGUMENT);
        int code = -1;
        assert(rv32emu_exit_code(emu, &code) == RV32EMU_INVALID_STATE);
        assert(rv32emu_step(emu, 0) == RV32EMU_INVALID_ARGUMENT);
        rv32emu_status_t status = RV32EMU_OK;
        for (int i = 0; i < 100 && status == RV32EMU_OK; i++)
            status = rv32emu_step(emu, 1);
        assert(status == RV32EMU_HALTED);
        assert(rv32emu_exit_code(emu, &code) == RV32EMU_OK && code == 7);
        assert(rv32emu_step(emu, 1) == RV32EMU_HALTED);
        assert(rv32emu_write_memory(emu, 0, "x", 1) == RV32EMU_INVALID_STATE);
        rv32emu_destroy(emu);
    }
#ifdef API_TEST_ZIFENCEI
    test_set_pc_keeps_pending_fence_i(path);
#endif
    test_host_syscalls(path);
    /* A hot native loop must yield repeatedly and accept state changes. */
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    unsigned char loop[4];
    put32(loop, 0x0000006f);
    assert(rv32emu_write_memory(emu, 0x1000, loop, 4) == RV32EMU_OK);
    for (int slice = 0; slice < 100; slice++)
        assert(rv32emu_step(emu, 1000) == RV32EMU_OK);
    /* Redirect a hot loop to the original exit sequence via public state. */
    assert(rv32emu_set_reg(emu, 10, 23) == RV32EMU_OK);
    assert(rv32emu_set_pc(emu, 0x1004) == RV32EMU_OK);
    assert(rv32emu_step(emu, 100) == RV32EMU_HALTED);
    int redirected_code = -1;
    assert(rv32emu_exit_code(emu, &redirected_code) == RV32EMU_OK);
    assert(redirected_code == 23);
    rv32emu_destroy(emu);
    /* Also destroy while yielded, before any halt or PC edit clears state. */
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    assert(rv32emu_write_memory(emu, 0x1000, loop, 4) == RV32EMU_OK);
    assert(rv32emu_step(emu, 1000) == RV32EMU_OK);
    rv32emu_destroy(emu);
    assert(rv32emu_create(path, &options, &emu) == RV32EMU_OK);
    assert(rv32emu_step(emu, 100) == RV32EMU_HALTED);
    rv32emu_destroy(emu);
    assert(rv32emu_create(path, NULL, &emu) == RV32EMU_OK);
    uint32_t default_sp;
    assert(rv32emu_get_reg(emu, 2, &default_sp) == RV32EMU_OK);
    assert(read_word(emu, default_sp) == 1);
    assert(read_word(emu, default_sp + 8) == 0);
    char default_arg[2048];
    assert(strlen(path) < sizeof(default_arg));
    assert(rv32emu_read_memory(emu, read_word(emu, default_sp + 4), default_arg,
                               strlen(path) + 1) == RV32EMU_OK);
    assert(!strcmp(default_arg, path));
    assert(rv32emu_halt(emu) == RV32EMU_OK);
    int halted_code = -1;
    assert(rv32emu_exit_code(emu, &halted_code) == RV32EMU_OK);
    assert(halted_code == 0);
    assert(rv32emu_step(emu, 1) == RV32EMU_HALTED);
    rv32emu_destroy(emu);
#ifdef API_TEST_SDL
    test_sdl_lifecycle(path);
#endif
    assert(!remove(path));
    puts("Public API tests passed");
    return 0;
}
