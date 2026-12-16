/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Platform-neutral GPU buffer object and memory operations.
 *
 * The interface is deliberately smaller than an IOMMU mapper: a backend
 * allocates real backing, maps an IOVA window and performs the CPU cache
 * maintenance around device access.  The fake backend used by the host tests
 * is the first implementation; the real IOKit/SMMU backend must supply the
 * same four operations without changing callers.
 *
 * A BO is a single-owner lease.  Every successful alloc stamps a nonzero lease
 * generation on the object so a component that registers leases can tell lease
 * N from a later lease that reuses the same address.  A cache operation or
 * unmap that cannot be completed poisons the lease so the backing stays
 * retained; the caller must not release poisoned memory until an independent
 * reset proves quiescence.
 *
 * Two further guards keep a lease from drifting away from its owner:
 *   - map_owner.  A lease created by an owner that has not proven an IOVA
 *     domain (the platform adapter in this round) is not mappable through the
 *     public path; only yudi_gpu_bo_map_owned() with the recorded owner value
 *     may map it.  This is a cooperative C gate, not a privilege boundary: it
 *     stops an ordinary caller from programming an IOVA for a lease whose CP
 *     domain is unproven, and it makes the misuse visible in map_refused.
 *   - dma_active.  Device-DMA ownership is a retention condition that only a
 *     proven quiesce/reset owner may clear; the plain setter refuses to clear
 *     it so a caller cannot free a BO the ring still references.
 */
#ifndef YUDI_GPU_BO_H
#define YUDI_GPU_BO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GPU_BO_PAGE_BYTES 4096u

/* Generic API sanity bounds for the host implementation.  They are not
 * claims about yudi's IAS/OAS: stage19b measured OAS=36 while the SMMU's
 * UBS field reported 48.  Backends may impose tighter platform limits. */
#define YUDI_GPU_BO_MAX_BYTES (UINT64_C(1) << 40)
#define YUDI_GPU_BO_MAX_ALIGN (UINT64_C(1) << 48)

#define YUDI_GPU_BO_READ (UINT32_C(1) << 0)
#define YUDI_GPU_BO_WRITE (UINT32_C(1) << 1)
/* Default is cacheable CPU memory; this asks for a non-cacheable mapping. */
#define YUDI_GPU_BO_UNCACHED (UINT32_C(1) << 2)
#define YUDI_GPU_BO_CONTIGUOUS (UINT32_C(1) << 3)
#define YUDI_GPU_BO_FLAGS_MASK \
    (YUDI_GPU_BO_READ | YUDI_GPU_BO_WRITE | YUDI_GPU_BO_UNCACHED | \
     YUDI_GPU_BO_CONTIGUOUS)

/* Map ownership.  YUDI_GPU_BO_OWNER_NONE is an ordinary lease that may use the
 * public map path.  Any other value claims the lease for an owner that must
 * present the same value to yudi_gpu_bo_map_owned().  Values at or above
 * YUDI_GPU_BO_OWNER_RESERVED_BASE are reserved for in-tree owners. */
#define YUDI_GPU_BO_OWNER_NONE UINT32_C(0)
#define YUDI_GPU_BO_OWNER_RESERVED_BASE UINT32_C(0x59440000)
/* The S2 platform adapter: fixed contiguous backing, CP SMMU still unproven. */
#define YUDI_GPU_BO_OWNER_ADAPTER UINT32_C(0x59444241)

/* Quiescence proof for clearing dma_active.  Only an independent reset owner
 * that has stopped device access may present one, and the lease generation
 * binding makes a proof captured for an earlier lease useless after reuse. */
#define YUDI_GPU_BO_QUIESCE_NONE UINT32_C(0)
#define YUDI_GPU_BO_QUIESCE_RESET_OWNER UINT32_C(1)

typedef struct {
    uint32_t lease_tag;   /* must equal bo->lease_tag */
    uint32_t owner_kind;  /* YUDI_GPU_BO_QUIESCE_* */
    uint64_t evidence_id; /* nonzero id of the reset/quiesce record */
} YudiGpuBoQuiesce;

enum {
    YUDI_GPU_BO_OK = 0,
    YUDI_GPU_BO_INVALID = -1,
    YUDI_GPU_BO_STATE = -2,
    YUDI_GPU_BO_IO = -3
};

typedef enum {
    YUDI_GPU_CACHE_CLEAN = 0,           /* CPU writes -> device reads */
    YUDI_GPU_CACHE_INVALIDATE = 1,      /* device writes -> CPU reads */
    YUDI_GPU_CACHE_CLEAN_INVALIDATE = 2
} YudiGpuCacheOp;

typedef struct {
    void *cpu;                 /* CPU mapping; valid for every page */
    uint64_t bytes;            /* page-rounded backing length */
    uint64_t physical;         /* first physical page, zero when unknown */
    uint64_t device_address;   /* backend default GPU address, zero if none */
    uint32_t flags;            /* YUDI_GPU_BO_* */
} YudiGpuMemAllocation;

typedef struct {
    void *cookie;
    /* Wire at least bytes, aligned to align.  On success every output field
     * is filled; bytes is rounded up to a page multiple and must not exceed
     * YUDI_GPU_BO_MAX_BYTES.  Failure leaves no allocation owned by the
     * caller. */
    int (*alloc)(void *cookie, uint64_t bytes, uint64_t align, uint32_t flags,
                 YudiGpuMemAllocation *out);
    /* Release the exact allocation returned by alloc. */
    int (*free)(void *cookie, const YudiGpuMemAllocation *allocation);
    /* Map allocation into the device address space at iova/bytes. */
    int (*map)(void *cookie, const YudiGpuMemAllocation *allocation,
               uint64_t iova, uint64_t bytes, uint32_t flags);
    int (*unmap)(void *cookie, const YudiGpuMemAllocation *allocation,
                 uint64_t iova, uint64_t bytes);
    /* offset/bytes are inside the allocation; op selects direction. */
    int (*cache_sync)(void *cookie, const YudiGpuMemAllocation *allocation,
                      uint64_t offset, uint64_t bytes, YudiGpuCacheOp op);
} YudiGpuMemOps;

typedef struct {
    const YudiGpuMemOps *ops;
    YudiGpuMemAllocation allocation;
    uint64_t iova;
    uint64_t mapped_bytes;
    uint32_t flags;
    /* Nonzero while the lease is live.  It changes on every alloc, including a
     * realloc of the same object, so a registry that stores only the address
     * cannot confuse two leases. */
    uint32_t lease_tag;
    /* YUDI_GPU_BO_OWNER_*; nonzero blocks the public map path. */
    uint32_t map_owner;
    /* Public map attempts refused because the lease is claimed.  Diagnostic
     * only: a refusal never clears allocation, mapping or poison state. */
    uint32_t map_refused;
    unsigned allocated;
    unsigned mapped;
    unsigned poisoned;
    /* Set by the submission/owner while the device may still read or write
     * this BO.  Unlike poisoned, this is a normal retention condition. */
    unsigned dma_active;
} YudiGpuBo;

/* Allocate backing and hold it unmapped.  The object must be zero-initialized
 * before its first alloc and must hold no live lease; alloc on a live lease is
 * STATE so a caller cannot zero a BO the ring still references.  align==0
 * means one page; otherwise align must be a power of two in
 * [4, YUDI_GPU_BO_MAX_ALIGN].  There is no 4096-byte upper ceiling: 64 KiB,
 * 2 MiB and larger powers are passed through to the backend.  Values below
 * 4096 are effectively promoted to page alignment for physical backing.
 * align describes the physical backing, not CPU-side over-alignment; CPU
 * mappings are only required to be page aligned.
 *
 * INVALID covers numeric contract violations (including oversized bytes and
 * align).  IO covers backend failure, including arena exhaustion, lack of a
 * suitable physically aligned block and backend arithmetic overflow.  A
 * backend physical address of zero means "unknown" and skips the alignment
 * check, except when CONTIGUOUS was requested. */
int yudi_gpu_bo_alloc(YudiGpuBo *bo, const YudiGpuMemOps *ops, uint64_t bytes,
                      uint64_t align, uint32_t flags);

/* Claim the lease for an owner.  Refused (STATE) on a poisoned or already
 * mapped lease; only the first claim sticks.  A claim never maps anything. */
int yudi_gpu_bo_bind_owner(YudiGpuBo *bo, uint32_t owner);

/* Map the whole backing at a page-aligned IOVA.  The public path refuses
 * (STATE) a claimed lease: an owner that has not proven its IOVA domain must
 * not obtain a device mapping.  A failed map leaves the BO unmapped and
 * unpoisoned so the caller can retry or release it. */
int yudi_gpu_bo_map(YudiGpuBo *bo, uint64_t iova);

/* Owner path for the same mapping.  owner must equal bo->map_owner and no
 * lease was ever claimed when owner is YUDI_GPU_BO_OWNER_NONE.
 *
 * owner is self-attested: this module only compares it with the claim recorded
 * at bind time, so a caller that knows the reserved value can present it.  It
 * separates "the owner that bound this lease" from "any caller", and the
 * mismatch is counted in map_refused; it is not a privilege boundary.  Only the
 * line that called yudi_gpu_bo_bind_owner() may map, and a real boundary needs
 * process separation this host model does not have. */
int yudi_gpu_bo_map_owned(YudiGpuBo *bo, uint64_t iova, uint32_t owner);

/* Unmap.  This is the legal exit for any mapping, including one made through
 * the owner path.  Failure retains the mapping and poisons the lease. */
int yudi_gpu_bo_unmap(YudiGpuBo *bo);

/* Publish or acquire a subrange.  The BO must be mapped. */
int yudi_gpu_bo_cache_sync(YudiGpuBo *bo, uint64_t offset, uint64_t bytes,
                           YudiGpuCacheOp op);

/* Record explicit device-DMA ownership.  Submission sets it.  Clearing is
 * refused here: use yudi_gpu_bo_clear_dma_active() with a quiesce proof, so an
 * ordinary caller cannot release a BO the ring still references. */
int yudi_gpu_bo_set_dma_active(YudiGpuBo *bo, unsigned active);

/* Clear dma_active with an independent reset-owner proof.  The proof must name
 * this lease generation, carry a nonzero evidence id and be of kind
 * YUDI_GPU_BO_QUIESCE_RESET_OWNER.  A poisoned lease stays retained.
 *
 * The evidence id is self-attested: the module checks the shape and the lease
 * binding, not that the device really stopped.  A stale proof is rejected by
 * the generation, and dma_active stays set on refusal.  Only a reset owner that
 * performed the quiesce may present one. */
int yudi_gpu_bo_clear_dma_active(YudiGpuBo *bo, const YudiGpuBoQuiesce *proof);

/* Unmap (if needed) and free.  A poisoned or DMA-active BO is refused.  This
 * also stays available to a lease claimed by an owner: releasing is the leak
 * escape hatch, and the owner registry detects the bypass by lease generation.
 */
int yudi_gpu_bo_release(YudiGpuBo *bo);

/* True when [offset, offset+bytes) lies inside the allocation. */
int yudi_gpu_bo_range_valid(const YudiGpuBo *bo, uint64_t offset,
                            uint64_t bytes);

#ifdef __cplusplus
}
#endif
#endif
