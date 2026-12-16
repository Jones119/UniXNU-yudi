/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stdio.h>

#include "test_yudi_gpu_fake.h"
#include "yudi_fence.h"

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static FakeMem mem;

static int setup(YudiGpuBo *page, YudiFence *fence)
{
    const YudiGpuMemOps *ops = fake_mem_init(&mem);
    /* A fresh scenario: the fake arena is reset above, so the object must be
     * cleared before its first alloc (alloc never overwrites a live lease). */
    memset(page, 0, sizeof(*page));
    if (yudi_gpu_bo_alloc(page, ops, 4096, 0,
                          YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE) !=
        YUDI_GPU_BO_OK)
        return -1;
    if (yudi_gpu_bo_map(page, 0x20000000u) != YUDI_GPU_BO_OK)
        return -1;
    return yudi_fence_init(fence, page, 4);
}

static void test_complete_and_timeout(void)
{
    YudiGpuBo page = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t observed = 0;

    CHECK(setup(&page, &fence) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_value(&fence, &observed) == YUDI_GPU_BO_OK);
    CHECK(observed == 0);
    CHECK(yudi_fence_arm(&fence, 0) == YUDI_GPU_BO_INVALID);
    CHECK(yudi_fence_arm(&fence, 5) == YUDI_GPU_BO_OK);

    fake_clock_init(&clock, 10);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 25, &observed) ==
          YUDI_FENCE_TIMEOUT);
    CHECK(fence.timeouts == 1);
    CHECK(observed == 0);
    CHECK(mem.cache_invalidate >= 3);
    /* Fence polling alone does not own submission/DMA state.  The ring or
     * platform layer must mark the page active before submission. */
    CHECK(!page.dma_active);

    *fake_bo_word(&page, 4) = 5;
    fake_clock_init(&clock, 10);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 25, &observed) ==
          YUDI_FENCE_COMPLETE);
    CHECK(observed == 5);
    CHECK(fence.waits == 2);
    CHECK(!fence.poisoned);
    CHECK(!page.dma_active);
    CHECK(yudi_gpu_bo_release(&page) == YUDI_GPU_BO_OK);
    CHECK(mem.free_calls == 1);
}

static void test_wrap_and_observe(void)
{
    YudiGpuBo page = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t observed = 0;

    CHECK(setup(&page, &fence) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, 0xfffffff0u) == YUDI_GPU_BO_OK);
    *fake_bo_word(&page, 4) = 2;
    fake_clock_init(&clock, 1);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 100, &observed) ==
          YUDI_FENCE_COMPLETE);
    CHECK(observed == 2);

    CHECK(yudi_fence_arm(&fence, 10) == YUDI_GPU_BO_OK);
    *fake_bo_word(&page, 4) = 9;
    fake_clock_init(&clock, 100);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 50, &observed) ==
          YUDI_FENCE_TIMEOUT);

    /* observe does not need arm and accepts any already-reached value. */
    *fake_bo_word(&page, 4) = 8;
    fake_clock_init(&clock, 1);
    CHECK(yudi_fence_observe(&fence, 7, &clock.ops, 100, &observed) ==
          YUDI_FENCE_COMPLETE);
    CHECK(observed == 8);
}

static void test_zero_timeout_single_read(void)
{
    YudiGpuBo page = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t observed = 0;
    unsigned cache_before;

    CHECK(setup(&page, &fence) == YUDI_GPU_BO_OK);
    fake_clock_init(&clock, 1000);

    cache_before = mem.cache_invalidate;
    *fake_bo_word(&page, 4) = 4;
    CHECK(yudi_fence_observe(&fence, 5, &clock.ops, 0, &observed) ==
          YUDI_FENCE_TIMEOUT);
    CHECK(observed == 4);
    CHECK(mem.cache_invalidate == cache_before + 1);
    CHECK(clock.calls == 0);

    /* Reaching the target on the first and only read must still complete. */
    cache_before = mem.cache_invalidate;
    CHECK(yudi_fence_observe(&fence, 4, &clock.ops, 0, &observed) ==
          YUDI_FENCE_COMPLETE);
    CHECK(observed == 4);
    CHECK(mem.cache_invalidate == cache_before + 1);
    CHECK(clock.calls == 0);

    /* wait() shares the same zero-timeout rule and arms timeout accounting. */
    CHECK(yudi_fence_arm(&fence, 9) == YUDI_GPU_BO_OK);
    cache_before = mem.cache_invalidate;
    CHECK(yudi_fence_wait(&fence, &clock.ops, 0, &observed) ==
          YUDI_FENCE_TIMEOUT);
    CHECK(observed == 4);
    CHECK(mem.cache_invalidate == cache_before + 1);
    CHECK(clock.calls == 0);
    CHECK(fence.timeouts == 1);

    /* A NULL clock also performs exactly one read and never needs time. */
    cache_before = mem.cache_invalidate;
    CHECK(yudi_fence_observe(&fence, 9, 0, 123456, &observed) ==
          YUDI_FENCE_TIMEOUT);
    CHECK(mem.cache_invalidate == cache_before + 1);
    CHECK(clock.calls == 0);
}

static void test_poison_and_arguments(void)
{
    YudiGpuBo page = {0};
    YudiFence fence;
    FakeClock clock;
    uint32_t observed = 0;
    YudiGpuBo unmapped = {0};

    memset(&unmapped, 0, sizeof(unmapped));
    CHECK(setup(&page, &fence) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_init(&fence, &page, 2) == YUDI_GPU_BO_INVALID);
    CHECK(yudi_fence_init(&fence, &page, 0) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_init(&fence, &page, 4096) == YUDI_GPU_BO_INVALID);

    CHECK(yudi_gpu_bo_alloc(&unmapped, fake_mem_init(&mem), 4096, 0,
                            YUDI_GPU_BO_READ) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_init(&fence, &unmapped, 0) == YUDI_GPU_BO_INVALID);

    CHECK(setup(&page, &fence) == YUDI_GPU_BO_OK);
    CHECK(yudi_fence_arm(&fence, 3) == YUDI_GPU_BO_OK);
    fake_clock_init(&clock, 1);
    mem.fail_cache_at = mem.cache_calls + 1;
    CHECK(yudi_fence_value(&fence, &observed) == YUDI_GPU_BO_IO);
    CHECK(fence.poisoned);
    CHECK(yudi_fence_wait(&fence, &clock.ops, 10, &observed) ==
          YUDI_FENCE_POISONED);
    CHECK(yudi_fence_value(&fence, &observed) == YUDI_GPU_BO_STATE);
    mem.fail_cache_at = 0;
}

int main(void)
{
    test_complete_and_timeout();
    test_wrap_and_observe();
    test_zero_timeout_single_read();
    test_poison_and_arguments();

    if (failures) {
        printf("test-yudi-fence: %d failure(s)\n", failures);
        return 1;
    }
    printf("test-yudi-fence: PASS\n");
    return 0;
}
