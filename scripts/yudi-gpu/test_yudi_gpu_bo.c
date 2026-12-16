/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>
#include <string.h>

#include "test_yudi_gpu_fake.h"
#include "yudi_gpu_bo.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static FakeMem mem;

static int overflow_alloc(void *cookie, uint64_t bytes, uint64_t align,
                          uint32_t flags, YudiGpuMemAllocation *out)
{
    (void)cookie; (void)bytes; (void)align; (void)flags;
    /* An oversized backend length is rejected before it can reach map. */
    out->cpu = (void *)(uintptr_t)0x1000;
    out->bytes = UINT64_MAX - 2048u;
    out->physical = 0;
    out->device_address = 0;
    return 0;
}

static int misaligned_alloc(void *cookie, uint64_t bytes, uint64_t align,
                            uint32_t flags, YudiGpuMemAllocation *out)
{
    (void)cookie; (void)bytes; (void)flags;
    out->cpu = (void *)(uintptr_t)0x1000;
    out->bytes = 4096;
    out->physical = 0x10000;
    out->device_address = 0x10000;
    (void)align;
    return 0;
}

static int bad_alloc(void *cookie, uint64_t bytes, uint64_t align,
                     uint32_t flags, YudiGpuMemAllocation *out)
{
    (void)cookie; (void)bytes; (void)align; (void)flags;
    out->cpu = 0;
    out->bytes = 4096;
    out->physical = 0x1000;
    out->device_address = 0x1000;
    return 0;
}

static void test_lifecycle(void)
{
    YudiGpuBo bo;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    CHECK(yudi_gpu_bo_alloc(&bo, ops, 8192, 8192,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE |
                            YUDI_GPU_BO_CONTIGUOUS) == YUDI_GPU_BO_OK);
    CHECK(bo.allocated && !bo.mapped && !bo.poisoned);
    CHECK(bo.allocation.bytes == 8192);
    CHECK((bo.allocation.physical & 4095u) == 0);
    CHECK((bo.allocation.physical & 8191u) == 0);
    CHECK(mem.last_alloc_align == 8192);
    CHECK(mem.alloc_calls == 1);

    CHECK(yudi_gpu_bo_map(&bo, 0x10000001u) == YUDI_GPU_BO_INVALID);
    CHECK(!bo.mapped);
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_OK);
    CHECK(bo.mapped && bo.mapped_bytes == 8192);
    CHECK(yudi_gpu_bo_map(&bo, 0x20000000u) == YUDI_GPU_BO_STATE);

    CHECK(yudi_gpu_bo_cache_sync(&bo, 0, 4096, YUDI_GPU_CACHE_CLEAN) ==
          YUDI_GPU_BO_OK);
    CHECK(mem.cache_clean == 1);
    CHECK(yudi_gpu_bo_cache_sync(&bo, 4096, 4096, YUDI_GPU_CACHE_INVALIDATE) ==
          YUDI_GPU_BO_OK);
    CHECK(mem.cache_invalidate == 1);
    CHECK(yudi_gpu_bo_cache_sync(&bo, 4096, 4096,
                                 YUDI_GPU_CACHE_CLEAN_INVALIDATE) ==
          YUDI_GPU_BO_OK);
    CHECK(mem.cache_clean_invalidate == 1);
    CHECK(yudi_gpu_bo_cache_sync(&bo, 8192, 4, YUDI_GPU_CACHE_CLEAN) ==
          YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_cache_sync(&bo, 0, 4, (YudiGpuCacheOp)7) ==
          YUDI_GPU_BO_INVALID);

    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_OK);
    CHECK(!bo.mapped);
    CHECK(yudi_gpu_bo_cache_sync(&bo, 0, 4, YUDI_GPU_CACHE_CLEAN) ==
          YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_STATE);

    CHECK(yudi_gpu_bo_map(&bo, 0x20000000u) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    CHECK(!bo.allocated && !bo.mapped);
    CHECK(mem.unmap_calls == 2);
    CHECK(mem.free_calls == 1);
}

static void test_range(void)
{
    YudiGpuBo bo;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_range_valid(&bo, 0, 4096));
    CHECK(yudi_gpu_bo_range_valid(&bo, 4092, 4));
    CHECK(!yudi_gpu_bo_range_valid(&bo, 4093, 4));
    CHECK(!yudi_gpu_bo_range_valid(&bo, 0, 0));
    CHECK(!yudi_gpu_bo_range_valid(&bo, 4097, 1));
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
}

static void test_invalid_arguments(void)
{
    YudiGpuBo bo;
    YudiGpuMemOps bad;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    CHECK(yudi_gpu_bo_alloc(0, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, 0, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 0, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 3, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, 0) == YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, UINT32_C(1) << 9) ==
          YUDI_GPU_BO_INVALID);

    bad = *ops;
    bad.alloc = 0;
    CHECK(yudi_gpu_bo_alloc(&bo, &bad, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
    bad = *ops;
    bad.cache_sync = 0;
    CHECK(yudi_gpu_bo_alloc(&bo, &bad, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
}

static void test_backend_failures(void)
{
    YudiGpuBo bo;
    YudiGpuMemOps bad;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    mem.fail_alloc_at = 1;
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_IO);
    CHECK(!bo.allocated);
    mem.fail_alloc_at = 0;

    bad = *ops;
    bad.alloc = bad_alloc;
    CHECK(yudi_gpu_bo_alloc(&bo, &bad, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_IO);
    CHECK(!bo.allocated);

    ops = fake_mem_init(&mem);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);

    mem.fail_map_at = 1;
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_IO);
    CHECK(!bo.mapped && !bo.poisoned);
    mem.fail_map_at = 0;
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_OK);

    mem.fail_cache_at = mem.cache_calls + 1;
    CHECK(yudi_gpu_bo_cache_sync(&bo, 0, 4, YUDI_GPU_CACHE_CLEAN) ==
          YUDI_GPU_BO_IO);
    CHECK(bo.poisoned);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_STATE);
    mem.fail_cache_at = 0;

    /* The arena is reused; reset both backends for the next case. */
    ops = fake_mem_init(&mem);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_OK);
    mem.fail_unmap_at = 1;
    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_IO);
    CHECK(bo.poisoned && bo.mapped);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_STATE);
    mem.fail_unmap_at = 0;

    ops = fake_mem_init(&mem);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    mem.fail_free_at = 1;
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_IO);
    CHECK(bo.poisoned);
    mem.fail_free_at = 0;
}

static void test_alignment_limits_and_arena(void)
{
    YudiGpuBo bo;
    YudiGpuMemOps bad;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    /* align values below a page are legal at the API and promoted by the
     * fake backend for physical backing. */
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 4, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(mem.last_alloc_align == 4096);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);

    ops = fake_mem_init(&mem);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 4096, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 65536, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(mem.last_alloc_align == 65536);
    CHECK((bo.allocation.physical & 65535u) == 0);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);

    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 4096, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 8192, 2 * 1024 * 1024,
                            YUDI_GPU_BO_READ) == YUDI_GPU_BO_OK);
    CHECK(mem.last_alloc_align == 2 * 1024 * 1024);
    CHECK((bo.allocation.physical & (2 * 1024 * 1024 - 1u)) == 0);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);

    /* Numeric overflow / unsupported API shape is INVALID before backend. */
    CHECK(yudi_gpu_bo_alloc(&bo, ops, UINT64_MAX, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, YUDI_GPU_BO_MAX_BYTES + 1, 0,
                            YUDI_GPU_BO_READ) == YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096,
                            YUDI_GPU_BO_MAX_ALIGN << 1,
                            YUDI_GPU_BO_READ) == YUDI_GPU_BO_INVALID);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 4097, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_INVALID);

    /* A backend that returns a misaligned physical block is rejected. */
    bad = *ops;
    bad.alloc = misaligned_alloc;
    CHECK(yudi_gpu_bo_alloc(&bo, &bad, 4096, 2 * 1024 * 1024,
                            YUDI_GPU_BO_READ) == YUDI_GPU_BO_IO);
    CHECK(!bo.allocated);

    /* An overflowing/oversized backend length is rejected. */
    bad = *ops;
    bad.alloc = overflow_alloc;
    CHECK(yudi_gpu_bo_alloc(&bo, &bad, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_IO);
    CHECK(!bo.allocated);

    /* Physical address arithmetic overflow inside the backend is IO. */
    ops = fake_mem_init(&mem);
    mem.next_physical = UINT64_MAX - 2048u;
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 65536, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_IO);
    CHECK(!bo.allocated);

    /* The fixed fake arena reports exhaustion as backend IO, not INVALID. */
    ops = fake_mem_init(&mem);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, FAKE_MEM_ARENA_BYTES, 4096,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 4096, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_IO);
    CHECK(!bo.allocated);
}

static void test_active_dma_retention(void)
{
    YudiGpuBo bo;
    const YudiGpuMemOps *ops = fake_mem_init(&mem);

    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0,
                            YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&bo, 0x10000000u) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&bo, 1) == YUDI_GPU_BO_OK);
    CHECK(bo.dma_active);

    /* Active DMA is a retention condition, not an I/O failure: do not poison
     * the BO, but refuse both explicit unmap and release. */
    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_STATE);
    CHECK(bo.mapped && bo.allocated && !bo.poisoned);
    CHECK(mem.unmap_calls == 0 && mem.free_calls == 0);

    /* Duplicate activation is idempotent.  Only an explicit quiesce/reset
     * owner may clear it; fence completion alone must not do so. */
    CHECK(yudi_gpu_bo_set_dma_active(&bo, 1) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_set_dma_active(&bo, 0) == YUDI_GPU_BO_OK);
    CHECK(!bo.dma_active);
    CHECK(yudi_gpu_bo_unmap(&bo) == YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_OK);
    CHECK(mem.free_calls == 1);

    /* A failed cache operation also retains the BO and cannot be cleared by
     * merely clearing the active flag. */
    ops = fake_mem_init(&mem);
    CHECK(yudi_gpu_bo_alloc(&bo, ops, 4096, 0, YUDI_GPU_BO_READ) ==
          YUDI_GPU_BO_OK);
    CHECK(yudi_gpu_bo_map(&bo, 0x20000000u) == YUDI_GPU_BO_OK);
    mem.fail_cache_at = 1;
    CHECK(yudi_gpu_bo_cache_sync(&bo, 0, 4, YUDI_GPU_CACHE_CLEAN) ==
          YUDI_GPU_BO_IO);
    mem.fail_cache_at = 0;
    CHECK(yudi_gpu_bo_set_dma_active(&bo, 0) == YUDI_GPU_BO_STATE);
    CHECK(yudi_gpu_bo_release(&bo) == YUDI_GPU_BO_STATE);
    CHECK(mem.free_calls == 0);
}

int main(void)
{
    test_lifecycle();
    test_range();
    test_invalid_arguments();
    test_alignment_limits_and_arena();
    test_active_dma_retention();
    test_backend_failures();

    if (failures) {
        printf("test-yudi-gpu-bo: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-gpu-bo: PASS\n");
    return 0;
}
