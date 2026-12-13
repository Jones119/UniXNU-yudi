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

int main(void)
{
    test_lifecycle();
    test_range();
    test_invalid_arguments();
    test_backend_failures();

    if (failures) {
        printf("test-yudi-gpu-bo: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-gpu-bo: PASS\n");
    return 0;
}
