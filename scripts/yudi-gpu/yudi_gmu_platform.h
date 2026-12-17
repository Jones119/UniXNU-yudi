/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Offline yudi GMU/HFI platform mapping rules.
 *
 * These helpers do not touch hardware. They encode the address translation and
 * layout rules that a future platform backend must follow:
 *
 *   - KGSL register offsets are dwords. The GMU window is mapped at
 *     0x03d68000+0x37000, so byte = dword*4 - 0x68000. The GPU window is
 *     0x03d00000+0x40000, so byte = dword*4.
 *   - Firmware prealloc VAs fall into the stock gen7 regions below. The GMU
 *     firmware parser rejects anything else.
 *   - The HFI table is 840 B followed by three 4 KiB queues; the table IOVA
 *     must be 4 KiB aligned and fit in 32 bits.
 *   - The yudi GPU SMMU routes are SID 0/1/2/5 with mask 0x400.
 */
#ifndef YUDI_GMU_PLATFORM_H
#define YUDI_GMU_PLATFORM_H

#include <stdint.h>

#include "yudi_gmu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU_PLATFORM_GMU_BASE 0x03d68000u
#define YUDI_GMU_PLATFORM_GMU_SIZE 0x37000u
#define YUDI_GMU_PLATFORM_GPU_BASE 0x03d00000u
#define YUDI_GMU_PLATFORM_GPU_SIZE 0x40000u
#define YUDI_GMU_PLATFORM_GMU_BIAS 0x68000u

#define YUDI_GMU_PLATFORM_HFI_TABLE_BYTES 840u
#define YUDI_GMU_PLATFORM_HFI_QUEUE0_OFFSET 848u
#define YUDI_GMU_PLATFORM_HFI_QUEUE_BYTES 4096u
#define YUDI_GMU_PLATFORM_HFI_QUEUES 3u
#define YUDI_GMU_PLATFORM_HFI_BYTES 13136u

#define YUDI_GMU_PLATFORM_OK 0
#define YUDI_GMU_PLATFORM_INVALID (-1)
#define YUDI_GMU_PLATFORM_BOUNDS (-2)

#define YUDI_GMU_PLATFORM_SMMU_MASK 0x400u
#define YUDI_GMU_PLATFORM_SMMU_ROUTE_COUNT 4u

typedef struct {
    unsigned sid;
    unsigned mask;
    const char *client;
} YudiGmuSmmuRoute;

/* Translate a KGSL dword register into a byte offset inside the GMU or GPU
 * window. window is YUDI_GMU_WINDOW_GMU or YUDI_GMU_WINDOW_GPU; RSCC/PDC
 * translations are not defined here. Returns OK, INVALID for a bad window or
 * pointer, BOUNDS when the result leaves the mapped window. */
int yudi_gmu_platform_reg_offset(unsigned window, uint32_t dword,
                                 uint32_t *offset);

/* Stage23 prepare-only write gate. Explicitly rejects CM3 release, HFI INIT,
 * all reset/clock-controller windows and unlisted registers. */
int yudi_gmu_platform_prepare_write_allowed(unsigned window, uint32_t reg);

/* Stage31 release-only write gate: only WINDOW_GMU + CM3_SYSRESET with
 * value==0 (release) is allowed.  Rejects CM3_SYSRESET=1, HFI_CTRL_INIT,
 * every other register/window. */
int yudi_gmu_platform_stage31_write_allowed(unsigned window, uint32_t reg,
                                            uint32_t value);

/* Classify a firmware prealloc VA into YUDI_GMU_REGION_*; INVALID when the
 * range is empty, wraps or falls outside all five stock regions. */
int yudi_gmu_platform_classify(uint32_t address, uint32_t bytes);

/* Validate the HFI allocation: nonzero, 4 KiB aligned, fits in 32 bits and
 * covers the 840-byte table plus three 4096-byte queues. Returns OK or
 * INVALID. */
int yudi_gmu_platform_hfi_iova(uint64_t iova);

/* Fixed yudi GPU SMMU routes. SID 5 is the GMU; 0/1/2 are user/LPAC/secure.
 * Every route uses mask 0x400, so sid & mask must be zero. */
unsigned yudi_gmu_platform_route_count(void);
const YudiGmuSmmuRoute *yudi_gmu_platform_route(unsigned index);
int yudi_gmu_platform_route_valid(unsigned sid, unsigned mask);

#ifdef __cplusplus
}
#endif
#endif
