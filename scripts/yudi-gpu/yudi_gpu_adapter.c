/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_adapter.h"

/* Addresses of adapters that still own a lifecycle.  memset() cannot reach
 * this table, so a wiped adapter cannot re-initialize over its live registry. */
#define YUDI_GPU_ADAPTER_MAX_LIVE 32u

typedef struct {
    YudiGpuAdapter *adapter;
    uint32_t generation;
} AdapterLiveEntry;

static AdapterLiveEntry adapter_live[YUDI_GPU_ADAPTER_MAX_LIVE];
static uint32_t adapter_lifecycle_counter;

static void zero_bytes(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static int adapter_slot_find(const YudiGpuAdapter *adapter)
{
    for (unsigned i = 0; i < YUDI_GPU_ADAPTER_MAX_LIVE; ++i)
        if (adapter_live[i].adapter == adapter) return (int)i;
    return -1;
}

static int adapter_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_GPU_ADAPTER_MAX_LIVE; ++i)
        if (!adapter_live[i].adapter) return (int)i;
    return -1;
}

static uint32_t adapter_next_generation(void)
{
    ++adapter_lifecycle_counter;
    if (adapter_lifecycle_counter == 0) ++adapter_lifecycle_counter;
    return adapter_lifecycle_counter;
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
           adapter->idle_blocked || adapter->bypass_frees ||
           adapter->last_block || adapter->magic || adapter->generation;
}

/* Pointer match only: callers still need the generation check so a later lease
 * of the same object is not mistaken for the registered one. */
static int adapter_registry_find(const YudiGpuAdapter *adapter,
                                 const YudiGpuBo *bo)
{
    for (unsigned i = 0; i < adapter->owned_count; ++i)
        if (adapter->owned[i].bo == bo) return (int)i;
    return -1;
}

static void adapter_registry_add(YudiGpuAdapter *adapter, YudiGpuBo *bo)
{
    adapter->owned[adapter->owned_count].bo = bo;
    adapter->owned[adapter->owned_count].lease_tag = bo->lease_tag;
    ++adapter->owned_count;
}

static void adapter_registry_remove(YudiGpuAdapter *adapter, unsigned index)
{
    --adapter->owned_count;
    adapter->owned[index] = adapter->owned[adapter->owned_count];
    adapter->owned[adapter->owned_count].bo = 0;
    adapter->owned[adapter->owned_count].lease_tag = 0;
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
    int slot;

    if (!adapter) return YUDI_GPU_ADAPTER_INVALID;
    /* A live lifecycle at this address survives memset; re-initializing would
     * discard the registered leases and their retention evidence. */
    if (adapter_slot_find(adapter) >= 0) return YUDI_GPU_ADAPTER_STATE;
    /* Re-initializing a used adapter would erase its alloc/blocked ledger. */
    if (adapter_has_ledger(adapter)) return YUDI_GPU_ADAPTER_STATE;
    if (!mem || !mem->alloc || !mem->free || !mem->map || !mem->unmap ||
        !mem->cache_sync || (caps & ~YUDI_GPU_ADAPTER_CAPS_KNOWN))
        return YUDI_GPU_ADAPTER_INVALID;
    slot = adapter_slot_free();
    if (slot < 0) return YUDI_GPU_ADAPTER_STATE;

    zero_bytes(adapter, sizeof(*adapter));
    adapter->mem = mem;
    adapter->caps = caps;
    adapter->initialized = 1;
    adapter->magic = YUDI_GPU_ADAPTER_MAGIC;
    adapter->generation = adapter_next_generation();
    adapter_live[slot].adapter = adapter;
    adapter_live[slot].generation = adapter->generation;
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
    /* Claim the mapping for this adapter.  The CP domain is unproven, so an
     * ordinary caller must not be able to program an IOVA for this lease. */
    if (yudi_gpu_bo_bind_owner(bo, YUDI_GPU_BO_OWNER_ADAPTER) !=
        YUDI_GPU_BO_OK) {
        (void)yudi_gpu_bo_release(bo);
        ++adapter->alloc_refused;
        return YUDI_GPU_ADAPTER_STATE;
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
    /* Ownership is object identity plus lease generation, not "same backend".
     * A foreign BO, a struct copy, or a later lease of the same object must not
     * release a lease this adapter never handed out. */
    index = adapter_registry_find(adapter, bo);
    if (index < 0) return YUDI_GPU_ADAPTER_STATE;
    if (adapter->owned[index].lease_tag != bo->lease_tag) {
        /* The platform released this lease through the public BO API and the
         * object now carries another generation.  Drop the stale entry and
         * leave the live lease alone. */
        adapter_registry_remove(adapter, (unsigned)index);
        ++adapter->bypass_frees;
        return YUDI_GPU_ADAPTER_STATE;
    }
    /* The platform may have released the lease through the public BO API.
     * Nothing is released here, but the stale entry is dropped so the slot
     * and the object can be reused. */
    if (!bo->allocated || bo->ops != adapter->mem) {
        adapter_registry_remove(adapter, (unsigned)index);
        ++adapter->bypass_frees;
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

int yudi_gpu_adapter_bind_ring(YudiGpuAdapter *adapter, const YudiGpuRing *ring)
{
    if (!adapter || !ring) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;
    /* A wiped or foreign ring carries no lifecycle this adapter can trust. */
    if (!yudi_gpu_ring_live(ring) || !ring->programmed)
        return YUDI_GPU_ADAPTER_STATE;
    if (adapter->ring) {
        if (adapter->ring == ring &&
            adapter->ring_generation == ring->generation)
            return YUDI_GPU_ADAPTER_OK;
        /* Another ring lifecycle is already bound.  Accepting this one would
         * make idle() report drain for a ring whose evidence this adapter does
         * not hold. */
        return YUDI_GPU_ADAPTER_STATE;
    }
    adapter->ring = ring;
    adapter->ring_generation = ring->generation;
    return YUDI_GPU_ADAPTER_OK;
}

int yudi_gpu_adapter_idle(YudiGpuAdapter *adapter, YudiGpuRing *ring,
                          const YudiFenceClock *clock, uint32_t timeout_us)
{
    int status;

    if (!adapter || !ring) return YUDI_GPU_ADAPTER_INVALID;
    if (!adapter->initialized) return YUDI_GPU_ADAPTER_STATE;
    /* Ownership, not self-description: only the ring this adapter adopted may
     * be polled, and a later lifecycle at the same address is a different
     * owner.  Another live ring is refused even when it would pass the ring
     * module's checks, because this adapter holds no evidence for it. */
    if (!adapter->ring || adapter->ring != ring ||
        adapter->ring_generation != ring->generation)
        return YUDI_GPU_ADAPTER_STATE;
    if (!ring->programmed) return YUDI_GPU_ADAPTER_STATE;
    if (!ring->uses_register_rptr) {
        /* Both halves are required: a declared platform capability and the
         * evidence id bound on the ring.  Either one alone is a claim. */
        if (!(adapter->caps &
              YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE) ||
            ring->consumption_proof != YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE)
            return adapter_block(
                adapter, YUDI_GPU_ADAPTER_BLOCK_NO_CONSUMPTION_PROOF,
                &adapter->idle_blocked);
    }

    status = yudi_gpu_ring_idle(ring, clock, timeout_us);
    switch (status) {
    case YUDI_GPU_RING_OK:
        return YUDI_GPU_ADAPTER_OK;
    case YUDI_GPU_RING_TIMEOUT:
        return YUDI_GPU_ADAPTER_TIMEOUT;
    case YUDI_GPU_RING_BLOCKED:
        return adapter_block(
            adapter, YUDI_GPU_ADAPTER_BLOCK_NO_CONSUMPTION_PROOF,
            &adapter->idle_blocked);
    case YUDI_GPU_RING_IO:
        return YUDI_GPU_ADAPTER_IO;
    default:
        return YUDI_GPU_ADAPTER_STATE;
    }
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
 * leaves the object unallocated, and a bypass release followed by a realloc
 * leaves it carrying a different generation; both are reported separately. */
static void audit_registry(const YudiGpuAdapter *adapter,
                           YudiGpuAdapterAudit *out)
{
    for (unsigned i = 0; i < adapter->owned_count; ++i) {
        const YudiGpuBo *bo = adapter->owned[i].bo;
        if (!bo) {
            ++out->owned_stale;
            continue;
        }
        if (bo->allocated && bo->ops == adapter->mem) {
            /* The refusal counter lives on the object, not on the backend it
             * was refused for.  Counting it here means a lease reallocated on a
             * different backend (whose public map was refused by a different
             * owner) is not attributed to this adapter. */
            out->public_map_refusals += bo->map_refused;
            if (bo->lease_tag != adapter->owned[i].lease_tag) {
                ++out->owned_tag_mismatch;
                continue;
            }
            ++out->owned_bos;
            if (bo->mapped) ++out->owned_bo_mapped;
            continue;
        }
        ++out->owned_stale;
    }
    out->map_blocked_with_mapped_lease =
        (out->map_blocked > 0 && out->owned_bo_mapped > 0) ? 1u : 0u;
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
    out->idle_blocked = adapter->idle_blocked;
    out->last_block = adapter->last_block;
    out->bypass_frees = adapter->bypass_frees;
    out->blocked_total = adapter->map_blocked + adapter->unmap_blocked +
                         adapter->fence_blocked + adapter->rptr_blocked +
                         adapter->idle_blocked;
    audit_registry(adapter, out);

    if (ring) {
        out->ring_present = 1;
        out->ring_bound = (adapter->ring == ring &&
                           adapter->ring_generation == ring->generation) ? 1u
                                                                        : 0u;
        out->ring_live = (ring->magic == YUDI_GPU_RING_MAGIC &&
                          ring->generation != 0) ? 1u : 0u;
        out->ring_programmed = ring->programmed ? 1u : 0u;
        out->ring_poisoned = ring->poisoned ? 1u : 0u;
        out->ring_inflight = ring->inflight ? 1u : 0u;
        out->ring_timeout_latched = ring->timeout_latched ? 1u : 0u;
        out->ring_uses_register_rptr = ring->uses_register_rptr ? 1u : 0u;
        out->ring_submissions = ring->submissions;
        out->ring_fault_count = ring->fault_count;
        out->ring_fault_status = ring->fault_status;
        out->ring_consumption_proof = ring->consumption_proof;
        out->ring_idle_blocked = ring->idle_blocked;
        out->ring_cp_touched = ring->cp_touched ? 1u : 0u;
        /* RPTR == next is consumption evidence at the ring layer only, and
         * only when the observation source is proven.  A shadow ring that was
         * never bound (or a wiped object) cannot report consumption. */
        out->consumption_observed =
            (out->ring_live && ring->programmed && !ring->poisoned &&
             !ring->inflight && !ring->timeout_latched &&
             ring->submissions > 0 && ring->fault_count == 0 &&
             ring->consumption_proof != YUDI_GPU_RING_PROOF_NONE) ? 1u : 0u;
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

uint32_t yudi_gpu_adapter_generation(const YudiGpuAdapter *adapter)
{
    if (!adapter || adapter->magic != YUDI_GPU_ADAPTER_MAGIC) return 0;
    return adapter->generation;
}

int yudi_gpu_adapter_retire(YudiGpuAdapter *adapter, uint32_t generation)
{
    int slot;

    if (!adapter) return YUDI_GPU_ADAPTER_INVALID;
    slot = adapter_slot_find(adapter);
    if (slot < 0) return YUDI_GPU_ADAPTER_STATE;
    /* The generation is compared against the value this module issued, so a
     * wiped object can still be retired by the owner that observed it while a
     * guessed or stale generation cannot. */
    if (generation == 0 || adapter_live[slot].generation != generation)
        return YUDI_GPU_ADAPTER_STATE;
    if (adapter->magic == YUDI_GPU_ADAPTER_MAGIC) {
        if (adapter->generation != generation) return YUDI_GPU_ADAPTER_STATE;
    } else if (adapter->generation != 0) {
        return YUDI_GPU_ADAPTER_STATE;
    }
    zero_bytes(adapter, sizeof(*adapter));
    adapter_live[slot].adapter = 0;
    adapter_live[slot].generation = 0;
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
    case YUDI_GPU_ADAPTER_BLOCK_NO_CONSUMPTION_PROOF:
        return "no proven consumption source: a shadow read pointer without a "
               "bound invalidate cannot prove the CP drained";
    default:
        return "unknown block reason";
    }
}
