/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only fake memory/reg/clock backends shared by the exec tests.
 * Every buffer comes from a fixed arena, so a poisoned BO that the production
 * policy refuses to release does not leak at exit. */
#ifndef TEST_YUDI_GPU_FAKE_H
#define TEST_YUDI_GPU_FAKE_H

#include <stdint.h>
#include <string.h>

#include "yudi_gpu_bo.h"
#include "yudi_gpu_ring.h"

#define FAKE_MEM_MAX_BOS 8
#define FAKE_MEM_ARENA_BYTES (UINT32_C(1) << 20)
#define FAKE_REG_WORDS 0x20000u

typedef struct {
    unsigned char *cpu;
    uint64_t bytes;
    uint64_t physical;
    uint64_t device_address;
    uint64_t mapped_iova;
    uint64_t mapped_bytes;
    uint32_t flags;
    unsigned used;
} FakeBo;

typedef struct {
    FakeBo bos[FAKE_MEM_MAX_BOS];
    unsigned char arena[FAKE_MEM_ARENA_BYTES];
    uint64_t arena_used;
    uint64_t next_physical;
    unsigned alloc_calls;
    unsigned free_calls;
    unsigned map_calls;
    unsigned unmap_calls;
    unsigned cache_calls;
    uint64_t last_alloc_align;
    unsigned cache_clean;
    unsigned cache_invalidate;
    unsigned cache_clean_invalidate;
    unsigned last_cache_op;
    uint64_t last_cache_offset;
    uint64_t last_cache_bytes;
    int fail_alloc_at;
    int fail_free_at;
    int fail_map_at;
    int fail_unmap_at;
    int fail_cache_at;
    YudiGpuMemOps ops;
} FakeMem;

static inline uint64_t fake_round_pages(uint64_t bytes)
{
    if (bytes > UINT64_MAX - 4095u) return 0;
    return (bytes + 4095u) & ~(uint64_t)4095u;
}

static inline FakeBo *fake_find_bo(FakeMem *m, uint64_t physical)
{
    for (unsigned i = 0; i < FAKE_MEM_MAX_BOS; ++i)
        if (m->bos[i].used && m->bos[i].physical == physical)
            return &m->bos[i];
    return 0;
}

static inline int fake_mem_alloc(void *cookie, uint64_t bytes, uint64_t align,
                                 uint32_t flags, YudiGpuMemAllocation *out)
{
    FakeMem *m = (FakeMem *)cookie;
    FakeBo *slot = 0;
    uint64_t rounded, start, physical;

    ++m->alloc_calls;
    if (m->fail_alloc_at && m->fail_alloc_at == (int)m->alloc_calls)
        return -1;
    if (!out || !bytes) return -1;
    /* Match yudi_gpu_bo_alloc(): page is the minimum physical alignment and
     * larger powers of two are accepted, not capped at 4096. */
    if (align < 4096u) align = 4096u;
    if (align > YUDI_GPU_BO_MAX_ALIGN || (align & (align - 1u)))
        return -1;
    rounded = fake_round_pages(bytes);
    if (!rounded || rounded > FAKE_MEM_ARENA_BYTES) return -1;

    start = (m->arena_used + 4095u) & ~(uint64_t)4095u;
    if (start > FAKE_MEM_ARENA_BYTES ||
        rounded > FAKE_MEM_ARENA_BYTES - start)
        return -1;

    physical = m->next_physical;
    if (physical > UINT64_MAX - (align - 1u)) return -1;
    physical = (physical + align - 1u) & ~(align - 1u);
    if (physical > UINT64_MAX - rounded) return -1;

    for (unsigned i = 0; i < FAKE_MEM_MAX_BOS; ++i) {
        if (!m->bos[i].used) {
            slot = &m->bos[i];
            break;
        }
    }
    if (!slot) return -1;

    memset(slot, 0, sizeof(*slot));
    slot->cpu = m->arena + start;
    slot->bytes = rounded;
    slot->physical = physical;
    slot->device_address = physical;
    slot->flags = flags;
    slot->used = 1;
    m->arena_used = start + rounded;
    m->next_physical = physical + rounded;
    m->last_alloc_align = align;

    out->cpu = slot->cpu;
    out->bytes = slot->bytes;
    out->physical = slot->physical;
    out->device_address = slot->device_address;
    out->flags = flags;
    return 0;
}

static inline int fake_mem_free(void *cookie,
                                const YudiGpuMemAllocation *allocation)
{
    FakeMem *m = (FakeMem *)cookie;
    FakeBo *slot;

    ++m->free_calls;
    if (m->fail_free_at && m->fail_free_at == (int)m->free_calls)
        return -1;
    if (!allocation) return -1;
    slot = fake_find_bo(m, allocation->physical);
    if (!slot) return -1;
    memset(slot, 0, sizeof(*slot));
    return 0;
}

static inline int fake_mem_map(void *cookie,
                               const YudiGpuMemAllocation *allocation,
                               uint64_t iova, uint64_t bytes, uint32_t flags)
{
    FakeMem *m = (FakeMem *)cookie;
    FakeBo *slot;

    (void)flags;
    ++m->map_calls;
    if (m->fail_map_at && m->fail_map_at == (int)m->map_calls) return -1;
    if (!allocation) return -1;
    slot = fake_find_bo(m, allocation->physical);
    if (!slot || !bytes || (iova & 4095u)) return -1;
    slot->mapped_iova = iova;
    slot->mapped_bytes = bytes;
    return 0;
}

static inline int fake_mem_unmap(void *cookie,
                                 const YudiGpuMemAllocation *allocation,
                                 uint64_t iova, uint64_t bytes)
{
    FakeMem *m = (FakeMem *)cookie;
    FakeBo *slot;

    ++m->unmap_calls;
    if (m->fail_unmap_at && m->fail_unmap_at == (int)m->unmap_calls)
        return -1;
    if (!allocation) return -1;
    slot = fake_find_bo(m, allocation->physical);
    if (!slot || slot->mapped_iova != iova || slot->mapped_bytes != bytes)
        return -1;
    slot->mapped_iova = 0;
    slot->mapped_bytes = 0;
    return 0;
}

static inline int fake_mem_cache_sync(void *cookie,
                                      const YudiGpuMemAllocation *allocation,
                                      uint64_t offset, uint64_t bytes,
                                      YudiGpuCacheOp op)
{
    FakeMem *m = (FakeMem *)cookie;

    ++m->cache_calls;
    if (m->fail_cache_at && m->fail_cache_at == (int)m->cache_calls)
        return -1;
    if (!allocation || offset + bytes > allocation->bytes || !bytes)
        return -1;
    m->last_cache_op = (unsigned)op;
    m->last_cache_offset = offset;
    m->last_cache_bytes = bytes;
    if (op == YUDI_GPU_CACHE_CLEAN) ++m->cache_clean;
    else if (op == YUDI_GPU_CACHE_INVALIDATE) ++m->cache_invalidate;
    else if (op == YUDI_GPU_CACHE_CLEAN_INVALIDATE)
        ++m->cache_clean_invalidate;
    else return -1;
    return 0;
}

static inline const YudiGpuMemOps *fake_mem_init(FakeMem *m)
{
    memset(m, 0, sizeof(*m));
    m->next_physical = 0x80000000ull;
    m->ops.cookie = m;
    m->ops.alloc = fake_mem_alloc;
    m->ops.free = fake_mem_free;
    m->ops.map = fake_mem_map;
    m->ops.unmap = fake_mem_unmap;
    m->ops.cache_sync = fake_mem_cache_sync;
    return &m->ops;
}

typedef struct {
    uint32_t words[FAKE_REG_WORDS];
    unsigned reads;
    unsigned writes;
    unsigned irq_waits;
    int fail_read_at;
    int fail_write_at;
    int irq_rc;
    uint32_t irq_status;
    YudiGpuRegOps ops;
} FakeRegs;

static inline int fake_reg_read(void *cookie, uint32_t reg, uint32_t *value)
{
    FakeRegs *r = (FakeRegs *)cookie;
    ++r->reads;
    if (r->fail_read_at && r->fail_read_at == (int)r->reads) return -1;
    if (!value || reg >= FAKE_REG_WORDS) return -1;
    *value = r->words[reg];
    return 0;
}

static inline int fake_reg_write(void *cookie, uint32_t reg, uint32_t value)
{
    FakeRegs *r = (FakeRegs *)cookie;
    ++r->writes;
    if (r->fail_write_at && r->fail_write_at == (int)r->writes) return -1;
    if (reg >= FAKE_REG_WORDS) return -1;
    r->words[reg] = value;
    return 0;
}

static inline int fake_reg_irq_wait(void *cookie, uint32_t irq_mask,
                                    uint32_t timeout_us, uint32_t *status)
{
    FakeRegs *r = (FakeRegs *)cookie;
    (void)irq_mask;
    (void)timeout_us;
    ++r->irq_waits;
    if (status) *status = r->irq_status;
    return r->irq_rc;
}

static inline const YudiGpuRegOps *fake_regs_init(FakeRegs *r)
{
    memset(r, 0, sizeof(*r));
    r->ops.cookie = r;
    r->ops.read_reg = fake_reg_read;
    r->ops.write_reg = fake_reg_write;
    r->ops.irq_wait = fake_reg_irq_wait;
    return &r->ops;
}

typedef struct {
    uint64_t now;
    uint64_t step;
    unsigned calls;
    YudiFenceClock ops;
} FakeClock;

static inline uint64_t fake_clock_now(void *cookie)
{
    FakeClock *c = (FakeClock *)cookie;
    ++c->calls;
    c->now += c->step;
    return c->now;
}

static inline void fake_clock_init(FakeClock *c, uint64_t step)
{
    c->now = 0;
    c->step = step;
    c->calls = 0;
    c->ops.cookie = c;
    c->ops.now_us = fake_clock_now;
}

static inline uint32_t *fake_bo_word(YudiGpuBo *bo, uint32_t offset)
{
    return (uint32_t *)(void *)((uint8_t *)bo->allocation.cpu + offset);
}

#endif
