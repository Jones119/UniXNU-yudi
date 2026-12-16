/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal yudi platform adapter for the BO/SMMU/ring/fence/PM4/SQE line.
 *
 * This adapter is the single place where a platform backend would be bound to
 * the S2 execution objects.  It deliberately implements only what yudi
 * evidence supports and reports the rest as BLOCKED instead of guessing:
 *
 *   alloc/free   fixed, physically contiguous, page-multiple backing only.
 *                There is no scattered request path and nothing is mapped.
 *   map/unmap    BLOCKED.  The CP domain SID/CB/ASID/IOVA permission, the
 *                per-BO CP context and the TLB ownership are UNKNOWN (see the
 *                UNKNOWN block in yudi_a730_cp.h), so no IOVA may be
 *                programmed and no page table may be installed for the CP.
 *                Lifting this needs a separately reviewed API, not a flag.
 *   fence        BLOCKED for the CP timestamp dword unless the caller
 *                declares a proven device-to-CPU invalidate.  Reading a stale
 *                cache line would fabricate completion.
 *   rptr shadow  The same rule for a read pointer kept in memory.  A register
 *                RPTR read needs no cache maintenance and is delegated.
 *   idle         RPTR == next proves CP consumption only.  global_idle stays
 *                zero because an independent reset-owner/quiesce proof is
 *                required and this adapter cannot supply it.
 *
 * The adapter never submits a packet, never programs a register, never runs
 * cache maintenance on its own and never clears a fault, timeout, in-flight
 * transaction or DMA-active BO.  yudi_gpu_adapter_audit() is a read-only
 * snapshot: it performs no MMIO and no MemOps call, and may run while any
 * object is retained.
 */
#ifndef YUDI_GPU_ADAPTER_H
#define YUDI_GPU_ADAPTER_H

#include <stdint.h>

#include "yudi_fence.h"
#include "yudi_gpu_bo.h"
#include "yudi_gpu_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Caller-declared platform capabilities.  They are evidence the adapter
 * cannot verify; caps == 0 is the only state yudi currently proves. */
#define YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE (UINT32_C(1) << 0)
#define YUDI_GPU_ADAPTER_CAPS_KNOWN \
    (YUDI_GPU_ADAPTER_CAP_DEVICE_TO_CPU_INVALIDATE)

/* Live leases one adapter can track.  Exhaustion is STATE, not an eviction. */
#define YUDI_GPU_ADAPTER_MAX_BOS 8u

typedef enum {
    YUDI_GPU_ADAPTER_OK = 0,
    YUDI_GPU_ADAPTER_INVALID = -1,
    YUDI_GPU_ADAPTER_STATE = -2,
    YUDI_GPU_ADAPTER_IO = -3,
    /* The operation was refused before any backend/MMIO access because the
     * platform has not proven the required capability.  It is not an I/O
     * error and must not be retried as one. */
    YUDI_GPU_ADAPTER_BLOCKED = -4,
    YUDI_GPU_ADAPTER_TIMEOUT = -5
} YudiGpuAdapterStatus;

/* Why the last blocked operation was refused. */
enum {
    YUDI_GPU_ADAPTER_BLOCK_NONE = 0,
    YUDI_GPU_ADAPTER_BLOCK_CP_SMMU_UNPROVEN = 1,
    YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE = 2
};

/* Evidence this adapter cannot produce yet.  Reported by the audit. */
#define YUDI_GPU_ADAPTER_OPEN_CP_SMMU_MAP (UINT32_C(1) << 0)
#define YUDI_GPU_ADAPTER_OPEN_DEVICE_INVALIDATE (UINT32_C(1) << 1)
#define YUDI_GPU_ADAPTER_OPEN_GLOBAL_QUIESCE (UINT32_C(1) << 2)

typedef struct {
    const YudiGpuMemOps *mem;
    uint32_t caps;
    unsigned initialized;
    /* BOs handed out by this adapter.  Free only accepts an exact member, so
     * a BO from another allocator (even on the same backend) or a by-value
     * copy is refused. */
    const YudiGpuBo *owned[YUDI_GPU_ADAPTER_MAX_BOS];
    unsigned owned_count;
    unsigned allocs;
    unsigned frees;
    unsigned alloc_refused;
    unsigned map_blocked;
    unsigned unmap_blocked;
    unsigned fence_blocked;
    unsigned fence_completions;
    unsigned fence_timeouts;
    unsigned rptr_blocked;
    unsigned rptr_reads;
    unsigned last_block;
} YudiGpuAdapter;

typedef struct {
    /* Adapter ledger, copied from the adapter without mutation. */
    uint32_t caps;
    unsigned allocs;
    unsigned frees;
    unsigned alloc_refused;
    unsigned map_blocked;
    unsigned unmap_blocked;
    unsigned fence_blocked;
    unsigned fence_completions;
    unsigned fence_timeouts;
    unsigned rptr_blocked;
    unsigned rptr_reads;
    unsigned last_block;
    unsigned blocked_total;
    /* Live leases registered by this adapter. */
    unsigned owned_bos;
    /* Entries whose BO was released outside adapter_free, awaiting the
     * self-heal in the next adapter_free call. */
    unsigned owned_stale;

    /* Ring snapshot; ring_present is zero when no ring was passed. */
    unsigned ring_present;
    unsigned ring_programmed;
    unsigned ring_poisoned;
    unsigned ring_inflight;
    unsigned ring_timeout_latched;
    unsigned ring_uses_register_rptr;
    unsigned ring_submissions;
    unsigned ring_fault_count;
    uint32_t ring_fault_status;

    /* BO snapshot over the zero, one or two BOs passed to the audit. */
    unsigned bo_count;
    unsigned bo_allocated;
    unsigned bo_mapped;
    unsigned bo_poisoned;
    unsigned bo_dma_active;
    unsigned bo_retained;

    /* Evidence class.  consumption_observed means "RPTR reached next at the
     * ring layer", nothing more.  global_idle is never proven here. */
    unsigned consumption_observed;
    unsigned global_idle;
    unsigned cp_smmu_map_proven;
    /* Caller declaration only.  It is never independent proof, so the open
     * DEVICE_INVALIDATE bit is reported regardless of this value. */
    unsigned device_invalidate_declared;
    unsigned open_evidence;
} YudiGpuAdapterAudit;

/* Zero-initialize a fresh instance before init.  init never clears a used
 * ledger: a retained/blocked adapter must be replaced, not re-initialized. */
int yudi_gpu_adapter_init(YudiGpuAdapter *adapter, const YudiGpuMemOps *mem,
                          uint32_t caps);

/* Allocate fixed contiguous backing and hold it unmapped.  bytes must be a
 * nonzero page multiple.  There is no non-contiguous path: a backend that
 * cannot report a physical base fails as IO and owns nothing.  The BO must be
 * zero-initialized before its first adapter alloc; a BO that is already
 * allocated, partially initialised or registered is refused as STATE before
 * any backend call, so a live lease can never be overwritten. */
int yudi_gpu_adapter_alloc(YudiGpuAdapter *adapter, YudiGpuBo *bo,
                           uint64_t bytes);

/* Release a BO this adapter allocated.  Refused (STATE) for a foreign BO,
 * a by-value copy, a mapped BO, an active/poisoned BO or any retained lease;
 * a mapped BO must be unmapped by its owner first.  A registry entry whose BO
 * was released directly through yudi_gpu_bo_release() is dropped (no backend
 * call) and also returns STATE, so the slot can be reused. */
int yudi_gpu_adapter_free(YudiGpuAdapter *adapter, YudiGpuBo *bo);

/* Map/unmap the BO for the CP domain.  Always BLOCKED in this round and never
 * touches the backend or the BO. */
int yudi_gpu_adapter_map(YudiGpuAdapter *adapter, const YudiGpuBo *bo,
                         uint64_t iova);
int yudi_gpu_adapter_unmap(YudiGpuAdapter *adapter, const YudiGpuBo *bo);

/* Wait for a CP timestamp fence.  Without a declared device-to-CPU invalidate
 * this returns BLOCKED with *observed == 0 and reads nothing, so a cached
 * value can never be reported as completion. */
int yudi_gpu_adapter_fence_wait(YudiGpuAdapter *adapter, YudiFence *fence,
                                const YudiFenceClock *clock,
                                uint32_t timeout_us, uint32_t *observed);

/* Read CP_RB_RPTR, or the fence-page shadow when the ring was programmed
 * without a register RPTR.  A shadow read is BLOCKED without a declared
 * invalidate; a register read is delegated unchanged. */
int yudi_gpu_adapter_read_rptr(YudiGpuAdapter *adapter, YudiGpuRing *ring,
                               uint32_t *rptr);

/* Read-only snapshot of the adapter, ring and up to two BOs.  It performs no
 * MMIO, no cache maintenance and no MemOps call, and clears no state. */
int yudi_gpu_adapter_audit(const YudiGpuAdapter *adapter,
                           const YudiGpuRing *ring,
                           const YudiGpuBo *ring_bo,
                           const YudiGpuBo *fence_bo,
                           YudiGpuAdapterAudit *out);

/* Stable human-readable reason for a YUDI_GPU_ADAPTER_BLOCK_* code. */
const char *yudi_gpu_adapter_block_reason(unsigned block);

#ifdef __cplusplus
}
#endif
#endif
