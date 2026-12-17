/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Minimal yudi platform adapter for the BO/SMMU/ring/fence/PM4/SQE line.
 *
 * This adapter is the single place where a platform backend would be bound to
 * the S2 execution objects.  It deliberately implements only what yudi
 * evidence supports and reports the rest as BLOCKED instead of guessing:
 *
 *   alloc/free   fixed, physically contiguous, page-multiple backing only.
 *                There is no scattered request path and nothing is mapped.
 *                The lease is claimed for this adapter, so the public map path
 *                refuses it; the adapter itself cannot map it either.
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
 *   idle         RPTR == next proves CP consumption only, and only when the
 *                observation is trustworthy: a shadow read additionally needs
 *                both the declared invalidate cap and an evidence id bound on
 *                the ring.  It is also restricted to the one ring adopted with
 *                yudi_gpu_adapter_bind_ring(), so a second live ring cannot be
 *                reported as drained under this adapter.  global_idle stays
 *                zero because an independent reset-owner/quiesce proof is
 *                required and this adapter cannot supply it.
 *
 * The adapter never submits a packet, never programs a register, never runs
 * cache maintenance on its own and never clears a fault, timeout, in-flight
 * transaction or DMA-active BO.  yudi_gpu_adapter_audit() is a read-only
 * snapshot: it performs no MMIO and no MemOps call, and may run while any
 * object is retained.
 *
 * Ownership registry: each lease is recorded as (object address, lease
 * generation).  A plain object match is not enough because the platform can
 * release a lease through the public BO API and reallocate the same object; the
 * later lease carries a new generation and is therefore never mistaken for the
 * one this adapter handed out.
 *
 * Lifecycle: an initialized adapter occupies a slot in the module live table.
 * memset() zeroes the struct but not the slot, so a wiped adapter cannot be
 * re-initialized and cannot silently orphan its registry.  Only an independent
 * reset owner may call yudi_gpu_adapter_retire() with the observed generation.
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

#define YUDI_GPU_ADAPTER_MAGIC UINT32_C(0x59444150) /* "YDAP" */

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
    YUDI_GPU_ADAPTER_BLOCK_NO_DEVICE_INVALIDATE = 2,
    /* A shadow read pointer has no proven consumption source, so idle could
     * only guess whether the CP drained. */
    YUDI_GPU_ADAPTER_BLOCK_NO_CONSUMPTION_PROOF = 3
};

/* Evidence this adapter cannot produce yet.  Reported by the audit. */
#define YUDI_GPU_ADAPTER_OPEN_CP_SMMU_MAP (UINT32_C(1) << 0)
#define YUDI_GPU_ADAPTER_OPEN_DEVICE_INVALIDATE (UINT32_C(1) << 1)
#define YUDI_GPU_ADAPTER_OPEN_GLOBAL_QUIESCE (UINT32_C(1) << 2)

/* One registered lease: object address plus the generation it was handed out
 * with.  Both must match for the entry to describe the live lease. */
typedef struct {
    const YudiGpuBo *bo;
    uint32_t lease_tag;
} YudiGpuAdapterLease;

typedef struct {
    const YudiGpuMemOps *mem;
    uint32_t caps;
    unsigned initialized;
    uint32_t magic;
    uint32_t generation;
    /* The single ring this adapter adopted, as (object address, ring lifecycle
     * generation).  adapter_idle() refuses every other live ring, so a second
     * programmed ring cannot be reported as drained under this adapter's
     * evidence.  Zero until yudi_gpu_adapter_bind_ring() succeeds. */
    const YudiGpuRing *ring;
    uint32_t ring_generation;
    /* BOs handed out by this adapter.  Free only accepts an exact member, so
     * a BO from another allocator (even on the same backend), a by-value copy
     * or a later lease of the same object is refused. */
    YudiGpuAdapterLease owned[YUDI_GPU_ADAPTER_MAX_BOS];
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
    unsigned idle_blocked;
    /* Entries dropped by free() because the platform bypassed the adapter and
     * released/reallocated the lease directly. */
    unsigned bypass_frees;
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
    unsigned idle_blocked;
    unsigned last_block;
    unsigned blocked_total;
    /* Live leases registered by this adapter. */
    unsigned owned_bos;
    /* Entries whose BO was released outside adapter_free, awaiting the
     * self-heal in the next adapter_free call. */
    unsigned owned_stale;
    /* Entries whose object is allocated but carries a different lease
     * generation: the platform released this lease and reallocated the same
     * object.  Counted separately from owned_stale because the object is live
     * and must not be freed through the stale entry. */
    unsigned owned_tag_mismatch;
    /* Registered leases that are mapped even though adapter map is BLOCKED.
     * This is a conflict marker, not an endorsement: map_blocked_with_mapped_
     * lease is set whenever both are true so a reader cannot see "map blocked"
     * and conclude that no mapping exists. */
    unsigned owned_bo_mapped;
    unsigned map_blocked_with_mapped_lease;
    /* Public map attempts this adapter's leases refused. */
    unsigned public_map_refusals;
    unsigned bypass_frees;

    /* Ring snapshot; ring_present is zero when no ring was passed.  ring_bound
     * is one only when that ring is the address/generation this adapter
     * adopted; a live but unbound ring reports zero here. */
    unsigned ring_present;
    unsigned ring_bound;
    unsigned ring_live;
    unsigned ring_programmed;
    unsigned ring_poisoned;
    unsigned ring_inflight;
    unsigned ring_timeout_latched;
    unsigned ring_uses_register_rptr;
    unsigned ring_submissions;
    unsigned ring_fault_count;
    uint32_t ring_fault_status;
    uint32_t ring_consumption_proof;
    unsigned ring_idle_blocked;
    unsigned ring_cp_touched;

    /* BO snapshot over the zero, one or two BOs passed to the audit. */
    unsigned bo_count;
    unsigned bo_allocated;
    unsigned bo_mapped;
    unsigned bo_poisoned;
    unsigned bo_dma_active;
    unsigned bo_retained;

    /* Evidence class.  consumption_observed means "RPTR reached next at the
     * ring layer with a proven observation source", nothing more.  global_idle
     * is never proven here. */
    unsigned consumption_observed;
    unsigned global_idle;
    unsigned cp_smmu_map_proven;
    /* Caller declaration only.  It is never independent proof, so the open
     * DEVICE_INVALIDATE bit is reported regardless of this value. */
    unsigned device_invalidate_declared;
    unsigned open_evidence;
} YudiGpuAdapterAudit;

/* Zero-initialize a fresh instance before init.  init never clears a used
 * ledger and refuses an address that still holds a live adapter: a
 * retained/blocked adapter must be retired by a reset owner, not re-initialized
 * or memset. */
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
 * a mapped BO must be unmapped by its owner first.  An entry whose BO was
 * released directly through yudi_gpu_bo_release(), or reallocated into a later
 * lease generation, is dropped without any backend call (STATE) and counted as
 * a bypass, so the slot can be reused but the new lease is never freed. */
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

/* Adopt the ring this adapter services.  The platform programs and submits
 * through the ring module; this records the object address plus the lifecycle
 * generation the ring module issued, which is the identity adapter_idle()
 * accepts.  The ring must already be live and programmed.  Re-binding to a
 * different object or generation is STATE: a new ring lifecycle needs a new
 * adapter lifecycle, not a silent hand-off.  Calling it again with the same
 * identity is a no-op. */
int yudi_gpu_adapter_bind_ring(YudiGpuAdapter *adapter, const YudiGpuRing *ring);

/* Poll for drain.  Only the ring adopted with yudi_gpu_adapter_bind_ring() is
 * accepted; any other live ring is STATE, because this adapter holds no
 * evidence for it.  A register RPTR is delegated.  A shadow RPTR additionally
 * requires the declared invalidate cap and an evidence id bound on the ring;
 * without both this returns BLOCKED and leaves every latch in place. */
int yudi_gpu_adapter_idle(YudiGpuAdapter *adapter, YudiGpuRing *ring,
                          const YudiFenceClock *clock, uint32_t timeout_us);

/* Read-only snapshot of the adapter, ring and up to two BOs.  It performs no
 * MMIO, no cache maintenance and no MemOps call, and clears no state. */
int yudi_gpu_adapter_audit(const YudiGpuAdapter *adapter,
                           const YudiGpuRing *ring,
                           const YudiGpuBo *ring_bo,
                           const YudiGpuBo *fence_bo,
                           YudiGpuAdapterAudit *out);

/* Lifecycle generation of a registered adapter; zero when the object holds no
 * live lease.  Read-only. */
uint32_t yudi_gpu_adapter_generation(const YudiGpuAdapter *adapter);

/* Retire an adapter.  Reserved for an independent reset owner: generation must
 * match the value this module issued for the address (a wiped object may be
 * retired with it because the module still remembers it).  It performs no
 * backend/MMIO call, zeroes the object and frees the live slot.  Leases still
 * registered stay the reset owner's responsibility; they are not freed or
 * unpoisoned here. */
int yudi_gpu_adapter_retire(YudiGpuAdapter *adapter, uint32_t generation);

/* Stable human-readable reason for a YUDI_GPU_ADAPTER_BLOCK_* code. */
const char *yudi_gpu_adapter_block_reason(unsigned block);

#ifdef __cplusplus
}
#endif
#endif
