/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_adapter.h"

static void zero_bytes(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

/* Any recorded operation means this instance is no longer fresh. */
static int adapter_has_ledger(const YudiGpuAdapter *adapter)
{
    return adapter->initialized || adapter->owned_count ||
           adapter->allocs || adapter->frees ||
           adapter->alloc_refused || adapter->map_blocked ||
           adapter->unmap_blocked || adapter->fence_blocked ||
           adapter->fence_completions || adapter->fence_timeouts ||
           adapter->rptr_blocked || adapter->rptr_reads ||
           adapter->last_block;
}

static int adapter_registry_find(const YudiGpuAdapter *adapter,
                                 const YudiGpuBo *bo)
{
    for (unsigned i = 0; i < adapter->owned_count; ++i)
        if (adapter->owned[i] == bo) return (int)i;
    return -1;
}

static void adapter_registry_add(YudiGpuAdapter *adapter, YudiGpuBo *bo)
{
    adapter->owned[adapter->owned_count++] = bo;
}

static void adapter_registry_remove(YudiGpuAdapter *adapter, unsigned index)
{
    --adapter->owned_count;
    adapter->owned[index] = adapter->owned[adapter->owned_count];
    adapter->owned[adapter->owned_count] = 0;
}

static int adapter_block(YudiGpuAdapter *adapter, unsigned reason,
                         unsigned *counter)
{
    adapter->last_block = reason;
    ++*counter;
    return YUDI_GPU_ADAPTER_BLOCKED;
}

int yudi_gpu_adapter_init(YudiGpuAdapter *adapter, const YudiGpuMemOps *mem,
                          uint32_t caps)
{
    if (!adapter) return YUDI_GPU_ADAPTER_INVALID;
    /* Re-initializing a used adapter would erase its alloc/blocked ledger. */
    if (adapter_has_ledger(adapter)) return YUDI_GPU_ADAPTER_STATE;
    if (!mem || !mem->alloc || !mem->free || !mem->map || !mem->unmap ||
        !mem->cache_sync || (caps & ~YUDI_GPU_ADAPTER_CAPS_KNOWN))
        return YUDI_GPU_ADAPTER_INVALID;

    zero_bytes(adapter, sizeof(*adapter));
    adapter->mem = mem;
    adapter->caps = caps;
    adapter->initialized = 1;
    return YUDI_GPU_ADAPTER_OK;
}

int yudi_gpu_adapter_alloc(YudiGpuAdapter *adapter, YudiGpuBo *bo,
                           uint64_t bytes)
{
    int status;

    if (!adapter || !bo) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;
    /* Never let yudi_gpu_bo_alloc() zero a live lease: that orphans the old
     * mapping and loses the retained allocation.  Also covers a partially
     * initialised object whose ops pointer is already set. */
    if (bo->allocated || bo->ops) return YUDI_GPU_ADAPTER_STATE;
    /* A stale registry entry means this object still belongs to a lease the
     * adapter never saw released; registering it again would double-count. */
    if (adapter_registry_find(adapter, bo) >= 0)
        return YUDI_GPU_ADAPTER_STATE;
    /* Fixed contiguous backing is carved in whole pages; a partial page would
     * alias the next fixed object. */
    if (bytes == 0 || (bytes & (YUDI_GPU_BO_PAGE_BYTES - 1u)) ||
        bytes > YUDI_GPU_BO_MAX_BYTES) {
        ++adapter->alloc_refused;
        return YUDI_GPU_ADAPTER_INVALID;
    }
    if (adapter->owned_count >= YUDI_GPU_ADAPTER_MAX_BOS)
        return YUDI_GPU_ADAPTER_STATE;

    status = yudi_gpu_bo_alloc(bo, adapter->mem, bytes,
                               YUDI_GPU_BO_PAGE_BYTES,
                               YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE |
                               YUDI_GPU_BO_CONTIGUOUS);
    if (status != YUDI_GPU_BO_OK) {
        /* Includes a backend that cannot report a physical base: contiguity
         * is then unproven and no allocation is owned by the caller. */
        ++adapter->alloc_refused;
        return YUDI_GPU_ADAPTER_IO;
    }
    adapter_registry_add(adapter, bo);
    ++adapter->allocs;
    return YUDI_GPU_ADAPTER_OK;
}

int yudi_gpu_adapter_free(YudiGpuAdapter *adapter, YudiGpuBo *bo)
{
    int index;
    int status;

    if (!adapter || !bo) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;
    /* Ownership is object identity, not "same backend": a foreign BO or a
     * struct copy must not release a lease this adapter never handed out. */
    index = adapter_registry_find(adapter, bo);
    if (index < 0) return YUDI_GPU_ADAPTER_STATE;
    /* The platform may have released the lease through the public BO API.
     * Nothing is released here, but the stale entry is dropped so the slot
     * and the object can be reused. */
    if (!bo->allocated || bo->ops != adapter->mem) {
        adapter_registry_remove(adapter, (unsigned)index);
        return YUDI_GPU_ADAPTER_STATE;
    }
    /* Only the owner that mapped the BO may unmap it. */
    if (bo->mapped) return YUDI_GPU_ADAPTER_STATE;

    status = yudi_gpu_bo_release(bo);
    if (status == YUDI_GPU_BO_OK) {
        adapter_registry_remove(adapter, (unsigned)index);
        ++adapter->frees;
        return YUDI_GPU_ADAPTER_OK;
    }
    return status == YUDI_GPU_BO_IO ? YUDI_GPU_ADAPTER_IO
                                    : YUDI_GPU_ADAPTER_STATE;
}

int yudi_gpu_adapter_map(YudiGpuAdapter *adapter, const YudiGpuBo *bo,
                         uint64_t iova)
{
    /* No IOVA is consumed: the CP domain cannot be programmed yet. */
    (void)iova;
    if (!adapter || !bo) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized || !bo->allocated)
        return YUDI_GPU_ADAPTER_STATE;
    return adapter_block(adapter, YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN,
                         &adapter->map_blocked);
}

int yudi_gpu_adapter_unmap(YudiGpuAdapter *adapter, const YudiGpuBo *bo)
{
    if (!adapter || !bo) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized || !bo->allocated)
        return YUDI_GPU_ADAPTER_STATE;
    return adapter_block(adapter, YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN,
                         &adapter->unmap_blocked);
}

int yudi_gpu_adapter_fence_wait(YudiGpuAdapter *adapter, YudiFence *fence,
                                const YudiFenceClock *clock,
                                uint32_t timeout_us, uint32_t *observed)
{
    YudiFenceStatus status;

    if (!adapter || !fence || !observed) return YUDI_GPU_ADAPTER_INVALID;
    /* Even a refused call must not leave a caller-visible stale reading. */
    *observed = 0;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;
    /* Without a proven device-to-CPU invalidate the dword may be a stale
     * cache line; reading it could report a target the CP never wrote. */
    if (!(adapter->caps & YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE))
        return adapter_block(adapter,
                             YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE,
                             &adapter->fence_blocked);

    status = yudi_fence_wait(fence, clock, timeout_us, observed);
    switch (status) {
    case YUDI_FENCE_COMPLETE:
        ++adapter->fence_completions;
        return YUDI_GPU_ADAPTER_OK;
    case YUDI_FENCE_TIMEOUT:
        ++adapter->fence_timeouts;
        return YUDI_GPU_ADAPTER_TIMEOUT;
    case YUDI_FENCE_POISONED:
        return YUDI_GPU_ADAPTER_STATE;
    default:
        return YUDI_GPU_ADAPTER_INVALID;
    }
}

int yudi_gpu_adapter_read_rptr(YudiGpuAdapter *adapter, YudiGpuRing *ring,
                               uint32_t *rptr)
{
    int status;

    if (!adapter || !ring || !rptr) return YUDI_GPU_ADAPTER_INVALID;
    /* Even a refused call must not leave a caller-visible stale reading. */
    *rptr = 0;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;
    if (!ring->programmed) return YUDI_GPU_ADAPTER_STATE;
    /* The in-memory read-pointer shadow follows the fence rule; a register
     * read does not depend on cache maintenance. */
    if (!ring->uses_register_rptr &&
        !(adapter->caps & YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE))
        return adapter_block(adapter,
                             YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE,
                             &adapter->rptr_blocked);

    status = yudi_gpu_ring_read_rptr(ring, rptr);
    if (status == YUDI_GPU_RING_OK) {
        ++adapter->rptr_reads;
        return YUDI_GPU_ADAPTER_OK;
    }
    return status == YUDI_GPU_RING_IO ? YUDI_GPU_ADAPTER_IO
                                      : YUDI_GPU_ADAPTER_STATE;
}

/* Pure field reads: no MemOps/MMIO call and no state change. */
static void audit_bo(const YudiGpuBo *bo, YudiGpuAdapterAudit *out)
{
    if (!bo) return;
    ++out->bo_count;
    if (!bo->allocated) return;
    ++out->bo_allocated;
    if (bo->mapped) ++out->bo_mapped;
    if (bo->poisoned) ++out->bo_poisoned;
    if (bo->dma_active) ++out->bo_dma_active;
    if (bo->poisoned || bo->dma_active) ++out->bo_retained;
}

/* Count registered leases without touching the backend.  A bypass release
 * leaves the object unallocated, which is reported as stale until free()
 * drops the entry. */
static void audit_registry(const YudiGpuAdapter *adapter,
                           YudiGpuAdapterAudit *out)
{
    for (unsigned i = 0; i < adapter->owned_count; ++i) {
        const YudiGpuBo *bo = adapter->owned[i];
        if (bo && bo->allocated && bo->ops == adapter->mem)
            ++out->owned_bos;
        else
            ++out->owned_stale;
    }
}

int yudi_gpu_adapter_audit(const YudiGpuAdapter *adapter,
                           const YudiGpuRing *ring,
                           const YudiGpuBo *ring_bo,
                           const YudiGpuBo *fence_bo,
                           YudiGpuAdapterAudit *out)
{
    if (!adapter || !out) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;

    zero_bytes(out, sizeof(*out));
    out->caps = adapter->caps;
    out->allocs = adapter->allocs;
    out->frees = adapter->frees;
    out->alloc_refused = adapter->alloc_refused;
    out->map_blocked = adapter->map_blocked;
    out->unmap_blocked = adapter->unmap_blocked;
    out->fence_blocked = adapter->fence_blocked;
    out->fence_completions = adapter->fence_completions;
    out->fence_timeouts = adapter->fence_timeouts;
    out->rptr_blocked = adapter->rptr_blocked;
    out->rptr_reads = adapter->rptr_reads;
    out->last_block = adapter->last_block;
    out->blocked_total = adapter->map_blocked + adapter->unmap_blocked +
                         adapter->fence_blocked + adapter->rptr_blocked;
    audit_registry(adapter, out);

    if (ring) {
        out->ring_present = 1;
        out->ring_programmed = ring->programmed ? 1u : 0u;
        out->ring_poisoned = ring->poisoned ? 1u : 0u;
        out->ring_inflight = ring->inflight ? 1u : 0u;
        out->ring_timeout_latched = ring->timeout_latched ? 1u : 0u;
        out->ring_uses_register_rptr = ring->uses_register_rptr ? 1u : 0u;
        out->ring_submissions = ring->submissions;
        out->ring_fault_count = ring->fault_count;
        out->ring_fault_status = ring->fault_status;
        /* RPTR == next is consumption evidence at the ring layer only. */
        out->consumption_observed =
            (ring->programmed && !ring->poisoned && !ring->inflight &&
             !ring->timeout_latched && ring->submissions > 0 &&
             ring->fault_count == 0) ? 1u : 0u;
    }
    audit_bo(ring_bo, out);
    audit_bo(fence_bo, out);

    out->cp_smmu_map_proven = 0;
    /* The capability is a caller declaration, not evidence: report it as
     * declared and keep the open item until a separate review proves it. */
    out->device_invalidate_declared =
        (adapter->caps & YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE) ? 1u
                                                                       : 0u;
    /* This adapter cannot prove global quiescence; only an independent
     * reset-owner may claim it. */
    out->global_idle = 0;
    out->open_evidence = YUDI_GPU_ADAPTER_OPEN_CP_SMMU_MAP |
                         YUDI_GPU_ADAPTER_OPEN_DEVICE_INVALIDATE |
                         YUDI_GPU_ADAPTER_OPEN_GLOBAL_QUIESCE;
    return YUDI_GPU_ADAPTER_OK;
}

const char *yudi_gpu_adapter_block_reason(unsigned block)
{
    switch (block) {
    case YUDI_GPU_ADAPTER_BLOCK_NONE:
        return "none";
    case YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN:
        return "CP SMMU unproven: CP domain SID/CB/ASID/IOVA permission, "
               "per-BO context and TLB ownership are unknown on yudi";
    case YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE:
        return "no proven device-to-CPU invalidate: a cached read cannot "
               "prove fence or read-pointer progress";
    default:
        return "unknown block reason";
    }
}
