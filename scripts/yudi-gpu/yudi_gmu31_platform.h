/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 platform record resolution and validation core (host-testable).
 *
 * The XNU glue reads the GMU/GPU windows, the GMU interrupt and the firmware
 * name out of the UniXNU device tree, and the readiness facts of the owning
 * subsystems (ICC release authority, RPMh, clock, power, SMMU, GMU prepare),
 * into one YudiGmu31PlatformRecord. This module only validates that record and
 * derives a fixed status: no IOKit, no libc, no MMIO, no RPMh send, no
 * CM3/HFI access and no eligibility or release_ready() change.
 *
 * Every missing node, missing value, malformed value or not-ready prerequisite
 * produces one fixed error code and a missing bit. `prepared` becomes 1 only
 * when the record is complete and every prerequisite is reported ready by its
 * owner; the production glue supplies no ready prerequisite yet, so the GMU31
 * board archive keeps failing closed at ERR_NOT_PREPARED.
 *
 * The window cross-check uses the recorded board evidence in
 * yudi_gmu_platform.h (GMU 0x03d68000+0x37000, GPU 0x03d00000+0x40000). The
 * values themselves always come from the platform tree; a difference is an
 * explicit mismatch error, never silently accepted. */
#ifndef YUDI_GMU31_PLATFORM_H
#define YUDI_GMU31_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_PLATFORM_VERSION 1u
#define YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME 64u
/* GIC SPI IDs used by this SoC stay below the 1024 architectural limit. */
#define YUDI_GMU31_PLATFORM_IRQ_MAX 1023u
#define YUDI_GMU31_PLATFORM_WINDOW_MIN 0x1000u

/* Facts the platform layer observed. Absent bits are explicit errors. */
enum {
    YUDI_GMU31_PLATFORM_OBS_GMU_NODE = 1u << 0,
    YUDI_GMU31_PLATFORM_OBS_GMU_WINDOW = 1u << 1,
    YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW = 1u << 2,
    YUDI_GMU31_PLATFORM_OBS_IRQ = 1u << 3,
    YUDI_GMU31_PLATFORM_OBS_FIRMWARE = 1u << 4
};

/* Prerequisite facts owned by other subsystems. Only their owners may report
 * these bits; the record never implies them. */
enum {
    YUDI_GMU31_PLATFORM_READY_ICC_RELEASE = 1u << 0,
    YUDI_GMU31_PLATFORM_READY_RPMH = 1u << 1,
    YUDI_GMU31_PLATFORM_READY_CLOCK = 1u << 2,
    YUDI_GMU31_PLATFORM_READY_POWER = 1u << 3,
    YUDI_GMU31_PLATFORM_READY_SMMU = 1u << 4,
    YUDI_GMU31_PLATFORM_READY_GMU_PREPARE = 1u << 5,
    YUDI_GMU31_PLATFORM_READY_ALL = (1u << 6) - 1u
};

enum {
    YUDI_GMU31_PLATFORM_OK = 0,
    /* NULL/version/size mismatch in the record or status argument. */
    YUDI_GMU31_PLATFORM_ERR_INPUT = -1,
    /* No GMU node was found in the platform tree. */
    YUDI_GMU31_PLATFORM_ERR_NODE_MISSING = -2,
    /* Node present but its reg/interrupt/firmware value is absent or unusable. */
    YUDI_GMU31_PLATFORM_ERR_REG_MISSING = -3,
    /* Window base/size are zero, misaligned, empty or wrap 32 bits. */
    YUDI_GMU31_PLATFORM_ERR_WINDOW = -4,
    /* Window differs from the recorded board evidence. */
    YUDI_GMU31_PLATFORM_ERR_WINDOW_MISMATCH = -5,
    YUDI_GMU31_PLATFORM_ERR_IRQ_MISSING = -6,
    YUDI_GMU31_PLATFORM_ERR_IRQ_RANGE = -7,
    YUDI_GMU31_PLATFORM_ERR_FIRMWARE_MISSING = -8,
    /* Firmware name is empty, unterminated, oversized or carries a separator
     * or control character. */
    YUDI_GMU31_PLATFORM_ERR_FIRMWARE_NAME = -9,
    /* A prerequisite bit is missing; see status->missing_mask. */
    YUDI_GMU31_PLATFORM_ERR_PREREQ = -10,
    /* The platform tree produced more than one candidate node, so no window can
     * be attributed with evidence. */
    YUDI_GMU31_PLATFORM_ERR_AMBIGUOUS = -11
};

/* Raw record observed by the platform glue. All window values are already
 * translated to 32-bit physical addresses. firmware_len excludes the NUL.
 * ambiguous is nonzero when the tree held more than one GMU/GPU candidate. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t observed_mask;
    uint32_t ready_mask;
    uint32_t ambiguous;
    uint32_t gmu_base;
    uint32_t gmu_size;
    uint32_t gpu_base;
    uint32_t gpu_size;
    uint32_t irq;
    uint32_t firmware_len;
    char firmware[YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME];
} YudiGmu31PlatformRecord;

/* Derived result. `prepared` is 1 only for YUDI_GMU31_PLATFORM_OK.
 * missing_mask uses the YUDI_GMU31_PLATFORM_OBS_* bits for platform facts the
 * tree did not provide and the YUDI_GMU31_PLATFORM_READY_* bits shifted left by
 * 8 for prerequisites whose owner did not report ready (the two bit sets would
 * otherwise overlap). */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t missing_mask;
    int error;
    uint32_t gmu_base;
    uint32_t gmu_size;
    uint32_t gpu_base;
    uint32_t gpu_size;
    uint32_t irq;
    uint32_t firmware_len;
    uint8_t prepared;
    uint8_t reserved[3];
} YudiGmu31PlatformStatus;

/* Validate the record and fill the status. The status is always written so a
 * caller can log the exact reason; the return value repeats status->error. */
int yudi_gmu31_platform_evaluate(const YudiGmu31PlatformRecord *record,
                                 YudiGmu31PlatformStatus *out_status);

/* Fixed, stable names for logs and reports. Unknown codes map to "unknown". */
const char *yudi_gmu31_platform_error_name(int error);

/* Prerequisite bits that must all be ready before any stage31 gate call. */
uint32_t yudi_gmu31_platform_required_ready(void);

#ifdef __cplusplus
}
#endif
#endif
