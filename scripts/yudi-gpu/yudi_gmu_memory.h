/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Offline yudi GMU memory and SMMU stage-1 dry-run planner.
 *
 * The planner turns the pinned yudi GMU firmware plus the HFI/log
 * reservations into an inactive native-4K page table.  It never touches MMIO:
 * every physical address is caller supplied, and the table pool is ordinary
 * caller-owned memory.  Activation, context-bank selection, ASID ownership,
 * stream attachment and cache maintenance stay with the platform layer.
 *
 * The mapping attributes mirror the pinned gen7 driver: GMU kernel blocks are
 * mapped with IOMMU_READ|IOMMU_WRITE|IOMMU_PRIV and no IOMMU_CACHE, which is
 * normal non-cacheable, outer shareable, privileged stage-1 memory.
 */
#ifndef YUDI_GMU_MEMORY_H
#define YUDI_GMU_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#include "ArmSmmu4KAudit.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU_MEMORY_MAX_BLOCKS 16u
#define YUDI_GMU_MEMORY_LOG_BYTES 0x4000u

/* Region tags outside the firmware VMA identifiers. */
#define YUDI_GMU_MEMORY_HFI 0x100u
#define YUDI_GMU_MEMORY_LOG 0x101u

typedef struct {
    uint32_t iova;
    uint32_t bytes;        /* original request, not page rounded */
    uint32_t mapped_bytes; /* page-rounded SMMU range */
    uint64_t physical;     /* first backing page; may be above 4 GiB */
    uint32_t region;       /* YUDI_GMU_REGION_* or YUDI_GMU_MEMORY_* */
    uint32_t persistent;
} YudiGmuMemoryBlock;

typedef struct {
    /* Backing pages come from [backing_base, backing_limit); both must be
     * 4 KiB aligned and lie below 1 << output_bits. */
    uint64_t backing_base;
    uint64_t backing_limit;
    /* Caller-owned contiguous table pool. */
    uint64_t table_physical;
    /* HFI table plus three queues; 4 KiB aligned and below 4 GiB. */
    uint32_t hfi_iova;
    /* Optional GMU log block; 0 disables it, otherwise 4 KiB aligned. */
    uint32_t log_iova;
    unsigned input_bits;  /* 32..48, must cover every IOVA */
    unsigned output_bits; /* 32..48, must cover every physical address */
    size_t leaf_budget;
} YudiGmuMemoryConfig;

typedef struct {
    size_t block_count;
    YudiGmuMemoryBlock blocks[YUDI_GMU_MEMORY_MAX_BLOCKS];
    size_t leaf_pages;
    size_t table_pages;
    uint64_t root_physical;
    uint64_t backing_end;
} YudiGmuMemoryPlan;

enum {
    YUDI_GMU_MEMORY_OK = 0,
    YUDI_GMU_MEMORY_INVALID = -1,
    YUDI_GMU_MEMORY_FIRMWARE = -2,
    YUDI_GMU_MEMORY_LAYOUT = -3,
    YUDI_GMU_MEMORY_CAPACITY = -4
};

/* Parse the firmware, reserve every non-TCM firmware block plus HFI and the
 * optional log, assign sequential backing pages and build the 4 KiB stage-1
 * tables.  Firmware payloads must fall inside a preceding prealloc block in
 * the same GMU VA region, as the stock find_gmu_memdesc path requires.
 * Rejects unaligned/overlapping ranges, a backing span that crosses the table
 * pool, and any table build failure.  On failure nothing is published. */
int yudi_gmu_memory_plan(const uint8_t *firmware, size_t firmware_bytes,
                         const YudiGmuMemoryConfig *config,
                         uint64_t *tables, size_t table_capacity_pages,
                         YudiGmuMemoryPlan *plan);

typedef struct {
    ArmSmmu4KConfig config;
    ArmSmmu4KResult result;
    ArmSmmu4KRange ranges[YUDI_GMU_MEMORY_MAX_BLOCKS];
    ArmSmmu4KAuditRegion region;
    unsigned char visited[64];
} YudiGmuMemoryAuditPlan;

/* Rebuild the exact declared ranges/result from a successful plan and walk
 * the actual descriptor graph through read_descriptor. No MMIO/context is
 * touched and no table content is used as a substitute for the physical
 * descriptor reads. visited storage is sized for up to 64 table pages. */
int yudi_gmu_memory_audit_declared(
    const YudiGmuMemoryConfig *config, const YudiGmuMemoryPlan *plan,
    const ArmSmmu4KTableIo *io, size_t table_capacity_pages,
    size_t read_budget, YudiGmuMemoryAuditPlan *audit,
    ArmSmmu4KAuditResult *result);

#ifdef __cplusplus
}
#endif
#endif
