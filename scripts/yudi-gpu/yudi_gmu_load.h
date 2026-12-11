/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage22 platform backend for loading GMU firmware without releasing CM3.
 *
 * SMMU-backed payloads are copied into the exact allocations represented by
 * YudiGmuMemoryPlan. ITCM/DTCM payloads are written through the GMU regmap
 * region using the stock gen7 dword register numbers. This module has no
 * start/reset or HFI operation and never frees a reservation after a payload
 * was attempted.
 */
#ifndef YUDI_GMU_LOAD_H
#define YUDI_GMU_LOAD_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu.h"
#include "yudi_gmu_memory.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stock gen7 load_tcm passes these dword offsets to device->regmap. The
 * ITCM immediate is 0x10000 | 0xb400; DTCM adds 0x1000. */
#define YUDI_GMU_LOAD_ITCM_START 0x1b400u
#define YUDI_GMU_LOAD_DTCM_START 0x1c400u
/* GMU resource 0x03d68000 relative to the GPU regmap base 0x03d00000. */
#define YUDI_GMU_LOAD_GMU_DWORD_BIAS 0x1a000u
#define YUDI_GMU_LOAD_GMU_BYTES 0x37000u
#define YUDI_GMU_LOAD_ITCM_BASE 0x00000000u
#define YUDI_GMU_LOAD_DTCM_BASE 0x10004000u
#define YUDI_GMU_LOAD_TCM_BYTES 0x4000u

typedef enum {
    YUDI_GMU_LOAD_OK = 0,
    YUDI_GMU_LOAD_ARGUMENT = -1,
    YUDI_GMU_LOAD_MAPPING = -2,
    YUDI_GMU_LOAD_BOUNDS = -3,
    YUDI_GMU_LOAD_MMIO = -4,
    YUDI_GMU_LOAD_VERIFY = -5,
    YUDI_GMU_LOAD_CACHE = -6
} YudiGmuLoadStatus;

typedef struct {
    /* Existing stage21 plan and its CPU-accessible contiguous backing. */
    const YudiGmuMemoryPlan *plan;
    void *mapping;
    uint64_t physical;
    size_t bytes;

    /* GMU MMIO callbacks use dword register numbers, not byte offsets. */
    void *cookie;
    int (*read32)(void *, unsigned window, uint32_t reg, uint32_t *value);
    int (*write32)(void *, unsigned window, uint32_t reg, uint32_t value);

    /* Cache publication for the exact written DRAM payload range. */
    void *clean_cookie;
    int (*clean)(void *, void *address, size_t bytes);
    unsigned verify_tcm;

    unsigned prealloc_calls;
    unsigned dram_blocks;
    unsigned tcm_blocks;
    unsigned tcm_writes;
    unsigned tcm_readbacks;
    size_t dram_bytes;
    size_t tcm_bytes;
    int last_failure;
    uint32_t last_address;
} YudiGmuLoadIo;

/* The stock KGSL register space uses dword indices. Only the two 16 KiB
 * TCM data windows are accessible through stage22 callbacks. */
int yudi_gmu_load_tcm_register(uint32_t reg);
int yudi_gmu_load_tcm_offset(uint32_t reg, uint32_t *offset);

/* YudiGmuOps callbacks. prealloc accepts only an exact existing block:
 * stage22 must not allocate implicitly or enlarge an earlier reservation. */
int yudi_gmu_load_prealloc(void *cookie, unsigned region, uint32_t address,
                           uint32_t bytes, unsigned persistent);
int yudi_gmu_load_block(void *cookie, unsigned region, uint32_t address,
                        const void *data, size_t bytes);

/* Initialize the planned HFI table/queues and zero the optional GMU log in
 * the same CPU backing used by the SMMU planner. Each exact range is cleaned
 * to the point of coherency. No doorbell, HFI command or MMIO is issued. */
int yudi_gmu_load_prepare_hfi_log(YudiGmuLoadIo *io);

/* Resolve an exact planned block to its CPU mapping. Exposed for the stage23
 * readback/audit path; returns YUDI_GMU_LOAD_MAPPING when absent. */
int yudi_gmu_load_cpu_range(YudiGmuLoadIo *io, unsigned region,
                            void **cpu, size_t *bytes);

#ifdef __cplusplus
}
#endif
#endif
