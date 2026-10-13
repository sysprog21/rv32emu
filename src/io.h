/*
 * rv32emu is freely redistributable under the MIT License. See the file
 * "LICENSE" for information on usage and redistribution of this file.
 */

#pragma once

#include <stdint.h>
#include <string.h>

/* main memory */
typedef struct {
    uint8_t *mem_base;
    uint64_t mem_size;
} memory_t;

/* Check if address range [addr, addr+size) is within guest RAM.
 * Prevents buffer overflow on multi-byte accesses near memory boundary.
 * Use size=0 for address-only validation (single byte or pre-validated size).
 */
#define GUEST_RAM_CONTAINS(mem, addr, size) \
    ((uint64_t) (addr) < (mem)->mem_size && \
     (uint64_t) (size) <= (mem)->mem_size - (uint64_t) (addr))

/* Create the process-wide memory arena; fails if one is already live. */
memory_t *memory_new(uint64_t size);

/* Delete the memory arena. NULL is accepted. */
void memory_delete(memory_t *m);

/* reclaim unused memory pages (incremental GC) */
void memory_gc(void);

/* get peak physical memory usage in bytes
 * With MMAP: actual physical memory via demand paging
 * On Windows: total arena size (up to 4 GiB), all of which is committed upfront
 *             even though physical pages are only assigned on first access
 * Otherwise: total allocated size (capped at 512MB)
 */
uint64_t memory_get_usage(void);

/* read an instruction from memory */
uint32_t memory_ifetch(uint32_t addr);
uint16_t memory_ifetch_half(uint32_t addr);

/* read a word from memory */
uint32_t memory_read_w(uint32_t addr);

/* read a short from memory */
uint16_t memory_read_s(uint32_t addr);

/* read a byte from memory */
uint8_t memory_read_b(uint32_t addr);

/* Read a length of data from memory.
 *
 * Returns false when [addr, addr + size) is not entirely inside the guest
 * address space. The destination is zero filled in that case, so a caller that
 * ignores the result still never observes host memory it did not ask for. This
 * mirrors the bounds checking in memory_write() and memory_fill(); the read
 * path must not be the one place a guest supplied address escapes the arena.
 */
bool memory_read(const memory_t *m, uint8_t *dst, uint32_t addr, uint32_t size);

/* write a length of data to memory */
static inline bool memory_write(memory_t *m,
                                uint32_t addr,
                                const uint8_t *src,
                                uint32_t size)
{
    /* Bounds checking to prevent buffer overflow */
    if (!GUEST_RAM_CONTAINS(m, addr, size))
        return false;
    memcpy(m->mem_base + addr, src, size);
    return true;
}

/* write a word to memory */
void memory_write_w(uint32_t addr, const uint8_t *src);

/* write a short to memory */
void memory_write_s(uint32_t addr, const uint8_t *src);

/* write a byte to memory */
void memory_write_b(uint32_t addr, const uint8_t *src);

/* write a length of certain value to memory */
static inline bool memory_fill(memory_t *m,
                               uint32_t addr,
                               uint32_t size,
                               uint8_t val)
{
    /* Bounds checking to prevent buffer overflow */
    if (!GUEST_RAM_CONTAINS(m, addr, size))
        return false;
    memset(m->mem_base + addr, val, size);
    return true;
}
