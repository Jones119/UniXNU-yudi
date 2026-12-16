/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_bo.h"

static void zero_bytes(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static int is_power_of_two(uint64_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

static uint64_t round_pages(uint64_t bytes)
{
    if (bytes > UINT64_MAX - YUDI_GPU_BO_PAGE_BYTES + 1u)
        return 0;
    return (bytes + YUDI_GPU_BO_PAGE_BYTES - 1u) &
           ~(uint64_t)(YUDI_GPU_BO_PAGE_BYTES - 1u);
}

int yudi_gpu_bo_range_valid(const YudiGpuBo *bo, uint64_t offset,
                            uint64_t bytes)
{
    if (!bo || !bo->allocated || bytes == 0)
        return 0;
    if (offset > bo->allocation.bytes)
        return 0;
    return bytes <= bo->allocation.bytes - offset;
}

int yudi_gpu_bo_alloc(YudiGpuBo *bo, const YudiGpuMemOps *ops, uint64_t bytes,
                      uint64_t align, uint32_t flags)
{
    YudiGpuMemAllocation allocation;
    const uint64_t requested = bytes;
    int status;

    if (!bo) return YUDI_GPU_BO_INVALID;
    zero_bytes(bo, sizeof(*bo));
    if (!ops || !ops->alloc || !ops->free || !ops->map || !ops->unmap ||
        !ops->cache_sync)
        return YUDI_GPU_BO_INVALID;
    if (bytes == 0 || bytes > YUDI_GPU_BO_MAX_BYTES)
        return YUDI_GPU_BO_INVALID;
    if ((flags & ~YUDI_GPU_BO_FLAGS_MASK) ||
        !(flags & (YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE)))
        return YUDI_GPU_BO_INVALID;
    if (align == 0) align = YUDI_GPU_BO_PAGE_BYTES;
    if (align < 4 || align > YUDI_GPU_BO_MAX_ALIGN ||
        !is_power_of_two(align))
        return YUDI_GPU_BO_INVALID;

    zero_bytes(&allocation, sizeof(allocation));
    status = ops->alloc(ops->cookie, requested, align, flags, &allocation);
    if (status) return YUDI_GPU_BO_IO;

    /* A backend must supply a complete, page-rounded result.  Reject rather
     * than trust a partially filled descriptor. */
    if (!allocation.cpu || allocation.bytes < requested ||
        allocation.bytes > YUDI_GPU_BO_MAX_BYTES ||
        (allocation.bytes & (YUDI_GPU_BO_PAGE_BYTES - 1u)) ||
        (allocation.physical & (YUDI_GPU_BO_PAGE_BYTES - 1u)) ||
        (allocation.device_address & (YUDI_GPU_BO_PAGE_BYTES - 1u)) ||
        (allocation.physical &&
         (allocation.physical & (align - 1u))) ||
        ((flags & YUDI_GPU_BO_CONTIGUOUS) && allocation.physical == 0)) {
        (void)ops->free(ops->cookie, &allocation);
        return YUDI_GPU_BO_IO;
    }

    bo->ops = ops;
    bo->allocation = allocation;
    bo->flags = flags;
    bo->allocated = 1;
    return YUDI_GPU_BO_OK;
}

int yudi_gpu_bo_map(YudiGpuBo *bo, uint64_t iova)
{
    uint64_t mapped;
    int status;

    if (!bo || !bo->allocated || bo->poisoned)
        return YUDI_GPU_BO_STATE;
    if (bo->mapped) return YUDI_GPU_BO_STATE;
    if (iova == 0 || (iova & (YUDI_GPU_BO_PAGE_BYTES - 1u)))
        return YUDI_GPU_BO_INVALID;
    mapped = round_pages(bo->allocation.bytes);
    if (mapped == 0 || iova >= UINT64_C(1) << 48 ||
        mapped > (UINT64_C(1) << 48) - iova)
        return YUDI_GPU_BO_INVALID;
    status = bo->ops->map(bo->ops->cookie, &bo->allocation, iova, mapped,
                          bo->flags);
    if (status) return YUDI_GPU_BO_IO;

    bo->iova = iova;
    bo->mapped_bytes = mapped;
    bo->mapped = 1;
    return YUDI_GPU_BO_OK;
}

int yudi_gpu_bo_unmap(YudiGpuBo *bo)
{
    if (!bo || !bo->allocated) return YUDI_GPU_BO_STATE;
    if (bo->poisoned || bo->dma_active) return YUDI_GPU_BO_STATE;
    if (!bo->mapped) return YUDI_GPU_BO_STATE;

    if (bo->ops->unmap(bo->ops->cookie, &bo->allocation, bo->iova,
                       bo->mapped_bytes)) {
        bo->poisoned = 1;
        return YUDI_GPU_BO_IO;
    }
    bo->mapped = 0;
    bo->iova = 0;
    bo->mapped_bytes = 0;
    return YUDI_GPU_BO_OK;
}

int yudi_gpu_bo_cache_sync(YudiGpuBo *bo, uint64_t offset, uint64_t bytes,
                           YudiGpuCacheOp op)
{
    if (!bo || !bo->allocated || !bo->mapped || bo->poisoned)
        return YUDI_GPU_BO_STATE;
    if (op < YUDI_GPU_CACHE_CLEAN || op > YUDI_GPU_CACHE_CLEAN_INVALIDATE)
        return YUDI_GPU_BO_INVALID;
    if (!yudi_gpu_bo_range_valid(bo, offset, bytes))
        return YUDI_GPU_BO_INVALID;

    if (bo->ops->cache_sync(bo->ops->cookie, &bo->allocation, offset, bytes,
                            op)) {
        bo->poisoned = 1;
        return YUDI_GPU_BO_IO;
    }
    return YUDI_GPU_BO_OK;
}

int yudi_gpu_bo_set_dma_active(YudiGpuBo *bo, unsigned active)
{
    if (!bo || !bo->allocated) return YUDI_GPU_BO_STATE;
    if (bo->poisoned && !active) return YUDI_GPU_BO_STATE;
    if (active && !bo->mapped) return YUDI_GPU_BO_STATE;
    bo->dma_active = active ? 1u : 0u;
    return YUDI_GPU_BO_OK;
}

int yudi_gpu_bo_release(YudiGpuBo *bo)
{
    if (!bo || !bo->allocated) return YUDI_GPU_BO_STATE;
    if (bo->poisoned || bo->dma_active) return YUDI_GPU_BO_STATE;

    if (bo->mapped && yudi_gpu_bo_unmap(bo) != YUDI_GPU_BO_OK)
        return YUDI_GPU_BO_STATE;
    if (bo->ops->free(bo->ops->cookie, &bo->allocation)) {
        bo->poisoned = 1;
        return YUDI_GPU_BO_IO;
    }
    zero_bytes(bo, sizeof(*bo));
    return YUDI_GPU_BO_OK;
}
