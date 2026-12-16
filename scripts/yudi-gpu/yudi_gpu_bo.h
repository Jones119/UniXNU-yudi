/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Platform-neutral GPU buffer object and memory operations.
 *
 * The interface is deliberately smaller than an IOMMU mapper: a backend
 * allocates real backing, maps an IOVA window and performs the CPU cache
 * maintenance around device access.  The fake backend used by the host tests
 * is the first implementation; the real IOKit/SMMU backend must supply the
 * same four operations without changing callers.
 *
 * A BO is a single-owner lease.  A cache operation or unmap that cannot be
 * completed poisons the lease so the backing stays retained; the caller must
 * not release poisoned memory until an independent reset proves quiescence.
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
    unsigned allocated;
    unsigned mapped;
    unsigned poisoned;
    /* Set by the submission/owner while the device may still read or write
     * this BO.  Unlike poisoned, this is a normal retention condition. */
    unsigned dma_active;
} YudiGpuBo;

/* Allocate backing and hold it unmapped.  align==0 means one page; otherwise
 * align must be a power of two in [4, YUDI_GPU_BO_MAX_ALIGN].  There is no
 * 4096-byte upper ceiling: 64 KiB, 2 MiB and larger powers are passed through
 * to the backend.  Values below 4096 are effectively promoted to page
 * alignment for physical backing.  align describes the physical backing, not
 * CPU-side over-alignment; CPU mappings are only required to be page aligned.
 *
 * INVALID covers numeric contract violations (including oversized bytes and
 * align).  IO covers backend failure, including arena exhaustion, lack of a
 * suitable physically aligned block and backend arithmetic overflow.  A
 * backend physical address of zero means "unknown" and skips the alignment
 * check, except when CONTIGUOUS was requested. */
int yudi_gpu_bo_alloc(YudiGpuBo *bo, const YudiGpuMemOps *ops, uint64_t bytes,
                      uint64_t align, uint32_t flags);

/* Map the whole backing at a page-aligned IOVA.  A failed map leaves the BO
 * unmapped and unpoisoned so the caller can retry or release it. */
int yudi_gpu_bo_map(YudiGpuBo *bo, uint64_t iova);

/* Unmap.  Failure retains the mapping and poisons the lease. */
int yudi_gpu_bo_unmap(YudiGpuBo *bo);

/* Publish or acquire a subrange.  The BO must be mapped. */
int yudi_gpu_bo_cache_sync(YudiGpuBo *bo, uint64_t offset, uint64_t bytes,
                           YudiGpuCacheOp op);

/* Record explicit device-DMA ownership.  Submission sets it; only the layer
 * that proves quiescence/reset may clear it.  Clearing after a cache/unmap
 * failure is refused because the mapping remains poisoned. */
int yudi_gpu_bo_set_dma_active(YudiGpuBo *bo, unsigned active);

/* Unmap (if needed) and free.  A poisoned BO is refused. */
int yudi_gpu_bo_release(YudiGpuBo *bo);

/* True when [offset, offset+bytes) lies inside the allocation. */
int yudi_gpu_bo_range_valid(const YudiGpuBo *bo, uint64_t offset,
                            uint64_t bytes);

#ifdef __cplusplus
}
#endif
#endif
