/*
 * rv32emu is freely redistributable under the MIT License. See the file
 * "LICENSE" for information on usage and redistribution of this file.
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if HAVE_MMAP
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
#elif defined(__EMSCRIPTEN__)
#include <unistd.h> /* sbrk */
#endif

#if defined(_WIN32)
#include <windows.h>
/* <psapi.h> requires <windows.h> first */
#include <psapi.h>
#endif

#include "io.h"
#include "log.h"

static uint8_t *data_memory_base;
static uint64_t data_memory_size;

#if HAVE_MMAP
/* Demand Paging Memory Management
 *
 * Memory is allocated in chunks on-demand using signal handling:
 * 1. Initial mapping uses PROT_NONE (no access, no physical memory)
 * 2. Access triggers SIGSEGV/SIGBUS, handler activates the chunk
 * 3. Unused chunks can be reclaimed via madvise(MADV_DONTNEED)
 *
 * This provides automatic memory growth with minimal initial footprint.
 */

/* Chunks are 2 MiB, the size of a transparent huge page: one fault activates
 * a chunk the kernel can back with one huge page, instead of 512 page faults.
 * Programs that touch gigabytes of guest memory spent 15% of their time on
 * 64 KiB chunks of 4 KiB pages.
 */
#define CHUNK_SHIFT 21
#define CHUNK_SIZE (1UL << CHUNK_SHIFT)
#define CHUNK_MASK (~(CHUNK_SIZE - 1))

/* Maximum chunks for a 4 GiB address space */
#define MAX_CHUNKS (0x100000000ULL >> CHUNK_SHIFT)
#define BITMAP_SIZE (MAX_CHUNKS / 8)

/* Bitmap tracking which chunks are activated */
static uint8_t chunk_bitmap[BITMAP_SIZE];

/* GC state: circular scan index */
static uint32_t gc_scan_idx;
static _Atomic uintptr_t last_retry_addr;

/* Statistics: current and peak number of activated chunks (atomic for signal
 * safety) */
static atomic_uint_fast32_t active_chunks;
static atomic_uint_fast32_t peak_chunks;

/* A full 4 GiB arena wraps like the RV32 address space: the page after its end
 * maps guest page 0 and the page before its start the last guest page, so a
 * native base register plus a 12-bit displacement that crosses either end
 * reaches the address the guest computes modulo 2^32. The two end chunks live
 * in a shared memory object, mapped in place and again as these mirrors; they
 * stay resident and outside the demand paging below. A mirror is one host
 * page, which may be larger than 4 KiB, so that the arena stays page aligned.
 */
static bool memory_mirrored;

/* The size of each mirror for an arena of @size bytes, or 0 for none. */
static size_t memory_mirror_size(uint64_t size)
{
    if (size != 0x100000000ULL)
        return 0;
    const long page = sysconf(_SC_PAGESIZE);
    return page > 0 && page <= (long) CHUNK_SIZE ? (size_t) page : 0;
}

/* Previous signal handlers to chain */
static struct sigaction prev_sigsegv_handler;
static struct sigaction prev_sigbus_handler;

static inline bool bitmap_test(uint32_t idx)
{
    return (chunk_bitmap[idx >> 3] & (1 << (idx & 7))) != 0;
}

static inline void bitmap_set(uint32_t idx)
{
    chunk_bitmap[idx >> 3] |= (1 << (idx & 7));
}

static inline void bitmap_clear(uint32_t idx)
{
    chunk_bitmap[idx >> 3] &= ~(1 << (idx & 7));
}

/* Check if a memory region is all zeros (for reclaim decision).
 * Uses byte-wise scan to avoid alignment issues with word-sized access.
 * Compiler may optimize this to SIMD operations where available.
 */
static bool is_region_zero(const uint8_t *ptr, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        if (ptr[i] != 0)
            return false;
    }
    return true;
}

/* Signal handler for demand paging
 *
 * Signal safety notes:
 * - Demand paging relies on host support for mprotect() in a signal handler
 * - Atomic operations with memory_order_relaxed are signal-safe
 * - Bitmap operations are on static memory with no locks
 * - No heap allocation or stdio calls in the handler
 */
static void memory_fault_handler(int sig, siginfo_t *si, void *context UNUSED)
{
    const int saved_errno = errno;
    uintptr_t fault_addr = (uintptr_t) si->si_addr;
    uintptr_t base = (uintptr_t) data_memory_base;
    uintptr_t end = base + data_memory_size;

    /* Check if fault is within our guest memory range */
    if (fault_addr >= base && fault_addr < end) {
        /* Calculate chunk boundaries relative to base address */
        uintptr_t offset = fault_addr - base;
        uintptr_t aligned_offset = offset & CHUNK_MASK;
        uintptr_t chunk_start = base + aligned_offset;
        uint32_t chunk_idx = aligned_offset >> CHUNK_SHIFT;

        /* Calculate chunk size (may be partial for last chunk) */
        size_t chunk_len = CHUNK_SIZE;
        if (chunk_start + CHUNK_SIZE > end) {
            /* Last partial chunk */
            chunk_len = end - chunk_start;
        }

        bool resume = false;
        if (mprotect((void *) chunk_start, chunk_len, PROT_READ | PROT_WRITE) ==
            0) {
            if (bitmap_test(chunk_idx)) {
                /* The chunk was activated by another thread after this fault
                 * was raised, or memory_gc is re-arming it. Access is restored
                 * above; retry once per address, since a second fault at the
                 * same address is real (SIGBUS, execute) and must not loop.
                 * The marker is a lock-free atomic because thread-local
                 * storage is not signal-safe on all hosts.
                 */
                resume = atomic_exchange_explicit(&last_retry_addr, fault_addr,
                                                  memory_order_relaxed) !=
                         fault_addr;
            } else {
                bitmap_set(chunk_idx);
                /* A stale retry must not outlive a re-arm */
                atomic_store_explicit(&last_retry_addr, 0,
                                      memory_order_relaxed);
                uint_fast32_t current =
                    atomic_fetch_add_explicit(&active_chunks, 1,
                                              memory_order_relaxed) +
                    1;
                uint_fast32_t peak =
                    atomic_load_explicit(&peak_chunks, memory_order_relaxed);
                while (current > peak) {
                    if (atomic_compare_exchange_weak_explicit(
                            &peak_chunks, &peak, current, memory_order_relaxed,
                            memory_order_relaxed))
                        break;
                }
                resume = true;
            }
        }
        if (resume) {
            errno = saved_errno;
            return; /* Resume execution */
        }
    }

    errno = saved_errno;

    /* Not our fault or mprotect failed - chain to previous handler */
    struct sigaction *prev =
        (sig == SIGSEGV) ? &prev_sigsegv_handler : &prev_sigbus_handler;

    /* SIG_DFL and SIG_IGN occupy the same union as sa_sigaction; inspect
     * them before SA_SIGINFO, which may remain set with either disposition.
     */
    if (prev->sa_handler == SIG_IGN)
        return;
    if (prev->sa_handler == SIG_DFL) {
        sigaction(sig, prev, NULL);
        raise(sig);
    } else if (prev->sa_flags & SA_SIGINFO) {
        prev->sa_sigaction(sig, si, context);
    } else {
        prev->sa_handler(sig);
    }
}

/* An anonymous shared memory object for the first and the last chunk of guest
 * RAM: POSIX shared memory whose name is removed at once.
 */
static int memory_shared_fd(void)
{
    static unsigned serial;
    char name[64];
    snprintf(name, sizeof(name), "/rv32emu-%ld-%u", (long) getpid(), serial++);
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0)
        shm_unlink(name);
    return fd;
}

/* Replace the end chunks of the reserved 4 GiB arena with the shared object
 * and map their @mirror bytes long mirrors next to it; see memory_mirrored.
 */
static bool memory_map_mirrors(size_t mirror)
{
    if (!mirror)
        return false;
    int fd = memory_shared_fd();
    if (fd < 0)
        return false;
    uint8_t *base = data_memory_base;
    const uint64_t last = data_memory_size - CHUNK_SIZE;
    const int prot = PROT_READ | PROT_WRITE;
    const int flags = MAP_SHARED | MAP_FIXED;
    bool ok = !ftruncate(fd, 2 * CHUNK_SIZE) &&
#ifdef __linux__
              /* ftruncate leaves the object sparse: reserve its pages now, or
               * a full /dev/shm turns the first touch into an endless SIGBUS.
               */
              !posix_fallocate(fd, 0, 2 * CHUNK_SIZE) &&
#endif
              mmap(base, CHUNK_SIZE, prot, flags, fd, 0) == base &&
              mmap(base + last, CHUNK_SIZE, prot, flags, fd, CHUNK_SIZE) ==
                  base + last &&
              mmap(base + data_memory_size, mirror, prot, flags, fd, 0) ==
                  base + data_memory_size &&
              mmap(base - mirror, mirror, prot, flags, fd,
                   2 * CHUNK_SIZE - mirror) == base - mirror;
    close(fd);
    if (!ok)
        return false;
    bitmap_set(0);
    bitmap_set(last >> CHUNK_SHIFT);
    atomic_store_explicit(&active_chunks, 2, memory_order_relaxed);
    atomic_store_explicit(&peak_chunks, 2, memory_order_relaxed);
    return true;
}

static bool install_signal_handlers(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = memory_fault_handler;
    sa.sa_flags = SA_SIGINFO; /* No SA_NODEFER: prevent reentrancy */
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGSEGV, &sa, &prev_sigsegv_handler) == -1) {
        rv_log_error("Failed to install SIGSEGV handler for demand paging");
        return false;
    }

    if (sigaction(SIGBUS, &sa, &prev_sigbus_handler) == -1) {
        rv_log_error("Failed to install SIGBUS handler for demand paging");
        sigaction(SIGSEGV, &prev_sigsegv_handler, NULL);
        return false;
    }

    return true;
}

static void restore_signal_handlers(void)
{
    sigaction(SIGSEGV, &prev_sigsegv_handler, NULL);
    sigaction(SIGBUS, &prev_sigbus_handler, NULL);
}

static void reset_paging_state(void)
{
    atomic_store_explicit(&last_retry_addr, 0, memory_order_relaxed);
    gc_scan_idx = 0;
    atomic_store_explicit(&active_chunks, 0, memory_order_relaxed);
    atomic_store_explicit(&peak_chunks, 0, memory_order_relaxed);
}
#endif /* HAVE_MMAP */

memory_t *memory_new(uint64_t size)
{
    /* Fast accessors and the fault handler share one process-wide arena. */
    if (!size || data_memory_base)
        return NULL;

    /* Maximum supported size is 4GB (32-bit address space).
     * The demand paging bitmap is sized for exactly 4GB.
     */
    if (size > 0x100000000ULL)
        return NULL;

    memory_t *mem = malloc(sizeof(memory_t));
    if (!mem)
        return NULL;

#if HAVE_MMAP
    const size_t guard = memory_mirror_size(size);
    /* Include alignment slack and mirrors without truncating on 32-bit hosts.
     */
    if (size > SIZE_MAX - CHUNK_SIZE - 2 * guard) {
        free(mem);
        return NULL;
    }

    /* Install signal handlers for demand paging */
    if (!install_signal_handlers()) {
        free(mem);
        return NULL;
    }

    /* Map memory with PROT_NONE initially - no physical memory allocated.
     * Chunks are activated on-demand when accessed (via signal handler).
     * MAP_NORESERVE ensures no swap space is reserved upfront.
     */
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
    /* Reserve a chunk more than needed so that the arena can start on a chunk
     * boundary, as huge pages require, then return the slack at either end.
     */
    const size_t span = size + 2 * guard;
    uint8_t *reserved =
        mmap(NULL, span + CHUNK_SIZE, PROT_NONE,
             MAP_ANONYMOUS | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    if (reserved == MAP_FAILED) {
        restore_signal_handlers();
        free(mem);
        return NULL;
    }
    data_memory_base =
        (uint8_t *) (((uintptr_t) reserved + guard + CHUNK_SIZE - 1) &
                     CHUNK_MASK);
    uint8_t *span_start = data_memory_base - guard;
    if (span_start > reserved)
        munmap(reserved, span_start - reserved);
    if (span_start + span < reserved + span + CHUNK_SIZE)
        munmap(span_start + span, reserved + CHUNK_SIZE - span_start);
#ifdef MADV_HUGEPAGE
    madvise(data_memory_base, size, MADV_HUGEPAGE);
#endif

    data_memory_size = size;
    memset(chunk_bitmap, 0, sizeof(chunk_bitmap));
    reset_paging_state();
    memory_mirrored = memory_map_mirrors(guard);
    if (guard && !memory_mirrored)
        rv_log_warn("Guest addresses will not wrap at 4 GiB in native code");
#elif defined(_WIN32)
    /* Windows assigns zeroed physical pages on first access, but charges the
     * whole arena against the system commit limit upfront.
     */
    data_memory_base =
        VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!data_memory_base) {
        rv_log_error("VirtualAlloc failed for %llu bytes: %lu",
                     (unsigned long long) size, GetLastError());
        free(mem);
        return NULL;
    }
    data_memory_size = size;
#else
    /* Fallback for systems without mmap (e.g., Emscripten).
     * Cannot use demand paging - physical memory is allocated upfront.
     * Limit to 512MB to avoid excessive memory consumption.
     * Build with HAVE_MMAP=1 for larger address spaces.
     */
#define MALLOC_MAX_SIZE (512UL * 1024 * 1024) /* 512 MB */
    if (size > MALLOC_MAX_SIZE) {
        free(mem);
        return NULL;
    }
#if defined(__EMSCRIPTEN__)
    /* Wasm memory grows zero-filled, and the browser commits its pages only
     * when they are first written. Clear just the part of the block below the
     * old break, which the allocator may have used before, and its first and
     * last pages, where it keeps its own links even in fresh memory; touching
     * the whole block would make all of guest RAM resident at once. This relies
     * on the break never moving down: Emscripten's dlmalloc cannot trim, and
     * emmalloc (under mimalloc) does only on an explicit malloc_trim(). No
     * other thread allocates meanwhile, since a VM starts its audio threads
     * later.
     */
    const uintptr_t old_break = (uintptr_t) sbrk(0);
#endif
    data_memory_base = malloc(size);
    if (!data_memory_base) {
        free(mem);
        return NULL;
    }
    /* Zero-initialize for consistent behavior */
#if defined(__EMSCRIPTEN__)
    const uintptr_t base = (uintptr_t) data_memory_base;
    const size_t page = 4096;
    size_t dirty = base < old_break ? old_break - base : 0;
    if (dirty < page)
        dirty = page;
    if (size <= 2 * page || dirty >= size - page) {
        memset(data_memory_base, 0, size);
    } else {
        memset(data_memory_base, 0, dirty);
        memset(data_memory_base + size - page, 0, page);
    }
#else
    memset(data_memory_base, 0, size);
#endif
    data_memory_size = size;
#undef MALLOC_MAX_SIZE
#endif

    mem->mem_base = data_memory_base;
    mem->mem_size = data_memory_size; /* Use actual allocated size */
#if HAVE_MMAP
    /* Only the fault handler reads these two before memory_delete() clears
     * them again, and the compiler cannot see the handler run. Without a
     * fence, LTO deletes both stores as dead and every fault then escapes.
     */
    atomic_signal_fence(memory_order_seq_cst);
#endif
    return mem;
}

void memory_delete(memory_t *mem)
{
    if (!mem)
        return;
#if HAVE_MMAP
    /* Restore handlers first to prevent use-after-free in signal handler */
    restore_signal_handlers();
    const size_t guard = memory_mirror_size(mem->mem_size);
    munmap(mem->mem_base - guard, mem->mem_size + 2 * guard);
    memory_mirrored = false;
#elif defined(_WIN32)
    VirtualFree(mem->mem_base, 0, MEM_RELEASE);
#else
    free(mem->mem_base);
#endif
    data_memory_base = NULL;
    data_memory_size = 0;
#if HAVE_MMAP
    reset_paging_state();
#endif
    free(mem);
}

/* Return peak physical memory usage in bytes.
 * With MMAP: Returns actual physical memory allocated via demand paging.
 * On Windows: Returns the peak working set of the whole process, as guest page
 * usage is not tracked yet.
 * Otherwise: Returns total arena size (no demand paging available).
 */
uint64_t memory_get_usage(void)
{
#if HAVE_MMAP
    /* Clamp to actual memory size to prevent overflow */
    uint32_t max_chunks = (data_memory_size + CHUNK_SIZE - 1) >> CHUNK_SHIFT;
    uint_fast32_t peak =
        atomic_load_explicit(&peak_chunks, memory_order_relaxed);
    uint32_t chunks = (peak < max_chunks) ? peak : max_chunks;
    return (uint64_t) chunks * CHUNK_SIZE;
#elif defined(_WIN32)
    /* The process peak outlives the arena, so report 0 without one */
    if (!data_memory_size)
        return 0;

    /* The K32 entry point lives in kernel32.dll, so psapi.dll is not needed */
    PROCESS_MEMORY_COUNTERS pmc = {.cb = sizeof(pmc)};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return pmc.PeakWorkingSetSize;
    return data_memory_size;
#else
    return data_memory_size;
#endif
}

/* Incremental garbage collection - scans one chunk per call.
 * Reclaims zeroed chunks by releasing physical pages (madvise)
 * and re-arming the fault handler (mprotect PROT_NONE).
 */
void memory_gc(void)
{
#if HAVE_MMAP
    uint32_t idx = gc_scan_idx;

    /* Only process chunks within our actual memory size */
    uint32_t max_idx = (data_memory_size + CHUNK_SIZE - 1) >> CHUNK_SHIFT;
    if (max_idx > MAX_CHUNKS)
        max_idx = MAX_CHUNKS;

    if (idx >= max_idx) {
        gc_scan_idx = 0;
        return;
    }

    /* Block signals during bitmap operations to prevent races with handler */
    sigset_t block_set, old_set;
    sigemptyset(&block_set);
    sigaddset(&block_set, SIGSEGV);
    sigaddset(&block_set, SIGBUS);
    sigprocmask(SIG_BLOCK, &block_set, &old_set);

    /* Check if this chunk is activated; mirrored end chunks stay resident */
    if (bitmap_test(idx) &&
        !(memory_mirrored && (!idx || idx == max_idx - 1))) {
        uint8_t *chunk_ptr =
            data_memory_base + ((uintptr_t) idx << CHUNK_SHIFT);

        /* Calculate chunk size (may be partial for last chunk) */
        size_t chunk_len = CHUNK_SIZE;
        uintptr_t chunk_end = (uintptr_t) chunk_ptr + CHUNK_SIZE;
        uintptr_t mem_end = (uintptr_t) data_memory_base + data_memory_size;
        if (chunk_end > mem_end)
            chunk_len = mem_end - (uintptr_t) chunk_ptr;

        /* Reclaim if chunk is all zeros */
        if (is_region_zero(chunk_ptr, chunk_len)) {
            /* Protect first to prevent races where chunk gets dirtied
             * between madvise and mprotect. Only proceed if successful.
             */
            if (mprotect(chunk_ptr, chunk_len, PROT_NONE) == 0) {
                /* Release physical pages back to OS (advisory) */
                madvise(chunk_ptr, chunk_len, MADV_DONTNEED);
                bitmap_clear(idx);
                uint_fast32_t current =
                    atomic_load_explicit(&active_chunks, memory_order_relaxed);
                if (current > 0)
                    atomic_fetch_sub_explicit(&active_chunks, 1,
                                              memory_order_relaxed);
            }
        }
    }

    /* Restore signal mask */
    sigprocmask(SIG_SETMASK, &old_set, NULL);

    /* Advance to next chunk (circular) */
    gc_scan_idx = (idx + 1) % max_idx;
#endif
}

/* memory_read() refuses a range outside guest RAM and zero fills dst, since
 * a guest chooses the address.  The fast accessors below skip bounds checking
 * for performance, so their callers must validate addresses; with MMAP an
 * out-of-bounds access triggers SIGSEGV that chains to the default handler.
 */

bool memory_read(const memory_t *mem,
                 uint8_t *dst,
                 uint32_t addr,
                 uint32_t size)
{
    if (!GUEST_RAM_CONTAINS(mem, addr, size)) {
        memset(dst, 0, size);
        return false;
    }
    memcpy(dst, mem->mem_base + addr, size);
    return true;
}

uint32_t memory_ifetch(uint32_t addr)
{
    if ((uint64_t) addr + sizeof(uint32_t) > data_memory_size)
        return 0;
    uint32_t val;
    memcpy(&val, data_memory_base + addr, sizeof(val));
    return val;
}

/* Page-straddling instructions fetch each half through its own translation. */
uint16_t memory_ifetch_half(uint32_t addr)
{
    if ((uint64_t) addr + sizeof(uint16_t) > data_memory_size)
        return 0;
    uint16_t val;
    memcpy(&val, data_memory_base + addr, sizeof(val));
    return val;
}

/* Safe unaligned memory access using memcpy (compiler optimizes to load/store)
 */
#define MEM_READ_IMPL(size, type)                            \
    type memory_read_##size(uint32_t addr)                   \
    {                                                        \
        type val;                                            \
        memcpy(&val, data_memory_base + addr, sizeof(type)); \
        return val;                                          \
    }

MEM_READ_IMPL(w, uint32_t)
MEM_READ_IMPL(s, uint16_t)
MEM_READ_IMPL(b, uint8_t)

#define MEM_WRITE_IMPL(size, type)                              \
    void memory_write_##size(uint32_t addr, const uint8_t *src) \
    {                                                           \
        memcpy(data_memory_base + addr, src, sizeof(type));     \
    }

MEM_WRITE_IMPL(w, uint32_t)
MEM_WRITE_IMPL(s, uint16_t)
MEM_WRITE_IMPL(b, uint8_t)
