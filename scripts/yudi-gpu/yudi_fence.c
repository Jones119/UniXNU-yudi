/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_fence.h"

#define YUDI_FENCE_SPIN_LIMIT 1000000u

static void zero_fence(YudiFence *fence)
{
    uint8_t *p = (uint8_t *)fence;
    for (size_t i = 0; i < sizeof(*fence); ++i) p[i] = 0;
}

static int fence_reached(uint32_t value, uint32_t target)
{
    return (int32_t)(value - target) >= 0;
}

static int fence_word(YudiFence *fence, uint32_t *value)
{
    volatile uint32_t *word;

    if (!fence || !fence->page || fence->poisoned)
        return YUDI_GPU_BO_STATE;
    if (yudi_gpu_bo_cache_sync(fence->page, fence->offset, 4,
                               YUDI_GPU_CACHE_INVALIDATE) != YUDI_GPU_BO_OK) {
        fence->poisoned = 1;
        return YUDI_GPU_BO_IO;
    }
    word = (volatile uint32_t *)((uint8_t *)fence->page->allocation.cpu +
                                 fence->offset);
    *value = *word;
    return YUDI_GPU_BO_OK;
}

int yudi_fence_init(YudiFence *fence, YudiGpuBo *page, uint32_t offset)
{
    if (!fence) return YUDI_GPU_BO_INVALID;
    zero_fence(fence);
    if (!page || !page->allocated || !page->mapped || page->poisoned)
        return YUDI_GPU_BO_INVALID;
    if ((offset & 3u) || !yudi_gpu_bo_range_valid(page, offset, 4))
        return YUDI_GPU_BO_INVALID;
    fence->page = page;
    fence->offset = offset;
    return YUDI_GPU_BO_OK;
}

int yudi_fence_arm(YudiFence *fence, uint32_t target)
{
    if (!fence || !fence->page || fence->poisoned)
        return YUDI_GPU_BO_STATE;
    if (target == 0) return YUDI_GPU_BO_INVALID;
    fence->target = target;
    fence->observed = 0;
    fence->armed = 1;
    return YUDI_GPU_BO_OK;
}

int yudi_fence_value(YudiFence *fence, uint32_t *value)
{
    if (!value) return YUDI_GPU_BO_INVALID;
    return fence_word(fence, value);
}

YudiFenceStatus yudi_fence_observe(YudiFence *fence, uint32_t target,
                                   const YudiFenceClock *clock,
                                   uint32_t timeout_us, uint32_t *observed)
{
    uint64_t start = 0;
    uint32_t value = 0;

    if (observed) *observed = 0;
    if (!fence || !fence->page) return YUDI_FENCE_INVALID;
    if (fence->poisoned) return YUDI_FENCE_POISONED;
    if (target == 0) return YUDI_FENCE_INVALID;
    if (clock && !clock->now_us) return YUDI_FENCE_INVALID;
    if (clock && timeout_us > 0) start = clock->now_us(clock->cookie);

    for (unsigned spin = 0; spin < YUDI_FENCE_SPIN_LIMIT; ++spin) {
        if (fence_word(fence, &value) != YUDI_GPU_BO_OK)
            return YUDI_FENCE_POISONED;
        if (observed) *observed = value;
        fence->observed = value;
        if (fence_reached(value, target)) return YUDI_FENCE_COMPLETE;
        /* NULL clock and zero timeout are explicitly single-observation
         * modes.  Do not query the clock merely to prove that zero elapsed. */
        if (!clock || timeout_us == 0) return YUDI_FENCE_TIMEOUT;
        if (clock->now_us(clock->cookie) - start >= timeout_us)
            return YUDI_FENCE_TIMEOUT;
    }
    return YUDI_FENCE_TIMEOUT;
}

YudiFenceStatus yudi_fence_wait(YudiFence *fence, const YudiFenceClock *clock,
                                uint32_t timeout_us, uint32_t *observed)
{
    if (observed) *observed = 0;
    if (!fence || !fence->page) return YUDI_FENCE_INVALID;
    if (fence->poisoned) return YUDI_FENCE_POISONED;
    if (!fence->armed) return YUDI_FENCE_INVALID;

    ++fence->waits;
    YudiFenceStatus status =
        yudi_fence_observe(fence, fence->target, clock, timeout_us, observed);
    if (status == YUDI_FENCE_TIMEOUT) ++fence->timeouts;
    if (status == YUDI_FENCE_POISONED) fence->poisoned = 1;
    return status;
}
