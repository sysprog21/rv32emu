# Embedding rv32emu

The native user-mode library runs RV32 ELF programs through the C API in
[`include/rv32emu.h`](../include/rv32emu.h). The header is self-contained and
supports C++ through `extern "C"`. Internal headers in `src/` are not part of
this interface. Recompile clients with the matching header when updating the
library. `rv32emu_options_t` can gain fields, and `rv32emu_options_init()`
writes all of them, so it would write past the end of the smaller struct in a
client built with an older header.

Build with your existing native user-mode configuration:

```sh
make -j8 library example-embed
build/embed path/to/program.elf arg1 arg2
make check-api
```

For a new checkout, run `make mini_defconfig` first for a smaller build without
SDL or floating point, or `make defconfig` for the default ISA and JIT support.
System emulation and WebAssembly configurations do not support this library
interface. The command-line emulator continues to build with `make`.

`make library` produces `build/librv32emu.a` and build-tree pkg-config metadata.
Use the same compiler toolchain as the library, especially with LTO enabled:

```sh
cc -c examples/embed.c -o build/my-host.o \
    $(pkg-config --cflags ./build/rv32emu.pc)
cc build/my-host.o -o build/my-host \
    $(pkg-config --libs --static ./build/rv32emu.pc)
```

The metadata includes configuration-specific dependencies such as SoftFloat and
SDL. These dependencies remain separate archives/libraries; copying just
`librv32emu.a` is insufficient. Paths refer to the checkout and should be
regenerated after moving it. `OUT=...` relocates generated build artifacts.

A typical lifecycle is:

```c
#include <rv32emu.h>

rv32emu_t *emu = NULL;
rv32emu_status_t status = rv32emu_create("program.elf", NULL, &emu);
if (status == RV32EMU_OK) {
    while ((status = rv32emu_step(emu, 1000)) == RV32EMU_OK) {
        /* Run other host work between execution slices. */
    }
    int guest_exit_code;
    if (status == RV32EMU_HALTED)
        rv32emu_exit_code(emu, &guest_exit_code);
    rv32emu_destroy(emu);
}
```

The complete executable example is [`examples/embed.c`](../examples/embed.c).
Use `rv32emu_options_init()` to select memory size (a multiple of 4 KiB and
the host page size, from 16 KiB to 4 GiB) and guest arguments. Without
options, the library allocates 64 MiB of guest address space and supplies the
ELF path as `argv[0]`. Input strings are needed only during creation. ELF and
allocation failures return `RV32EMU_CREATE_FAILED`, with the output handle set
to NULL, so the host may retry. Diagnostics go to the existing logger, whose
level creation sets to errors only for the whole process.

Read/write integer registers by architectural number and access the PC using
the dedicated functions. Memory copies check the complete range before touching
it. Memory writes are accepted only before the first execution slice, which
prevents modifying code that has already been translated, and while stopped at
a guest syscall, as described at the end of this document. Destroy and recreate
the instance to load another program. Step budgets are approximate instruction
counts and can overshoot at block boundaries. Guest I/O may block; a slice is
not a wall-clock deadline. Library instances enable native block deadlines
and disable JIT region/loop inlining so native loops yield to the host; CLI
instances retain their existing optimization policy. A manual halt of a running
instance is terminal and reads as exit code 0, or as the code given to
`rv32emu_halt_with_code()`; an internal fatal error halts with `EXIT_FAILURE`.

The current backend has process-global memory and dispatcher state. Only one
live instance is allowed; a second creation returns `RV32EMU_BUSY`. Serialize
all calls, including creation and destruction, and do not call the internal
`rv_*` API alongside the public API. The memory backend may install host signal
handlers for demand paging and restores them on destruction. Unless
`host_syscalls` is set, guest syscalls can access host files and standard
streams; this API does not provide isolation for untrusted programs.
Guest-opened streams are closed when the VM is destroyed; host standard streams
remain open.

Native builds use hidden symbol visibility by default. `RV32EMU_API` marks the
14 public entry points as visible, so embedding the static archive into a host
that exports symbols does not also export core or SoftFloat implementation
symbols. T2C-enabled builds retain five host services required by the optional
collector; the collector itself exports only its compile entry and three ABI
metadata symbols. Static archives still contain global cross-object symbols
needed by the linker; hidden visibility does not isolate their names from other
statically linked libraries.

## Servicing guest syscalls in the host

By default the library services guest syscalls itself. With `host_syscalls` set
in the creation options, every `ecall` makes `rv32emu_step()` return
`RV32EMU_SYSCALL` instead, with the PC already past the instruction:

```c
while ((status = rv32emu_step(emu, 1000)) == RV32EMU_OK ||
       status == RV32EMU_SYSCALL) {
    if (status == RV32EMU_OK)
        continue;
    uint32_t nr, a0;
    if (rv32emu_get_reg(emu, 17, &nr) != RV32EMU_OK &&
        (status = rv32emu_get_reg(emu, 5, &nr)) != RV32EMU_OK) /* RV32E: t0 */
        break;
    rv32emu_get_reg(emu, 10, &a0); /* a0 */
    if (nr == 93 || nr == 94)      /* exit, exit_group */
        rv32emu_halt_with_code(emu, (int) a0);
    else
        rv32emu_set_reg(emu, 10, (uint32_t) -38); /* -ENOSYS */
}
```

This host is deliberately minimal. It ends the guest on `exit` and answers every
other call with `-ENOSYS`, which means "not supported", so a guest that prints
shows nothing. A real host services the call at that point:

1. Read the number from `a7` and the arguments from `a0` to `a5`.
2. Copy in any data the call needs. A pointer argument is an address in guest
   memory, not a host pointer, so use `rv32emu_read_memory()`. The guest chooses
   the address and the length: check both, and limit the length before
   allocating a buffer.
3. Do the work: use a host file, serve data from memory, or refuse the call.
4. Copy out any data with `rv32emu_write_memory()` and put the result in `a0`.
   As on Linux, a failure is a negative error number.

For `write(fd, buffer, count)`, the host reads `count` bytes at the address in
`a1`, writes them wherever it maps the descriptor in `a0`, and sets `a0` to the
number of bytes written. `read` goes the other way: the host copies its data to
the address in `a1`. The next `rv32emu_step()` resumes the guest after the
`ecall`, where it finds the result in `a0`.

RV32E builds pass the syscall number in `t0` (register 5) rather than `a7`. They
have no register 17, so reading it fails and the loop above reads register 5
instead. Every `ecall` reaches the host, including rv32emu's private SDL calls
such as `0xBEEF`. The host owns termination: `exit` and `exit_group` do not halt
the guest by themselves.

While stopped at a syscall, the host may access registers, the PC and guest
memory. Memory written there is treated as data, as with the built-in `read`:
translated code is not dropped, and the guest must execute `FENCE.I` before
running code it received this way. That needs a build with Zifencei. The host
itself cannot drop translated code yet, so it cannot install new code in a
running guest as `execve` would. The option is fixed at creation because the JIT
compiles the address of the `ecall` handler into translated code.
