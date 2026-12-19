/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage5 platform-preparation validation (host-testable).
 *
 * Stage5 extends the v1 GMU/GPU geometry record (yudi_gmu31_platform.h) with
 * the facts the GMU/RSCC/PDC/GPU ADT nodes and the HFI prerequisite need:
 *
 *   - the RSCC, GMU PDC and GMU AO windows from the decoded stock FDT;
 *   - the HFI and GPU interrupt IDs next to the GMU interrupt;
 *   - the GMU clock and power-domain name lists;
 *   - the owner readiness mask (yudi_gmu31_ready.h), never implied here.
 *
 * The expected values are the recorded board evidence from
 * scripts/data/yudi-gpu-hardware-profile.json (stock decoded FDT, not an XNU
 * runtime measurement). A value that is present but different is a mismatch,
 * not a new fact; a value that is absent is its own error.
 *
 * This module validates only. It performs no IOKit call, no MMIO, no RPMh or
 * SMMU operation, no CM3/HFI access and changes no eligibility state. The
 * production glue supplies no ready owner, so stage5 never reports prepared.
 */
#ifndef YUDI_GMU31_STAGE5_H
#define YUDI_GMU31_STAGE5_H

#include <stdint.h>

#include "yudi_gmu31_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_STAGE5_VERSION 1u

/* Recorded board evidence. RSCC and AO overlap the GPU/GMU register ranges but
 * are separate ADT children with their own windows. */
#define YUDI_GMU31_STAGE5_RSCC_BASE 0x03d50000u
#define YUDI_GMU31_STAGE5_RSCC_SIZE 0x10000u
#define YUDI_GMU31_STAGE5_PDC_BASE 0x0b290000u
#define YUDI_GMU31_STAGE5_PDC_SIZE 0x10000u
#define YUDI_GMU31_STAGE5_AO_BASE 0x03d40000u
#define YUDI_GMU31_STAGE5_AO_SIZE 0x10000u

#define YUDI_GMU31_STAGE5_HFI_IRQ 304u
#define YUDI_GMU31_STAGE5_GPU_IRQ 300u
#define YUDI_GMU31_STAGE5_GMU_IRQ 305u

/* gmu_clk, cxo_clk, axi_clk, memnoc_clk, ahb_clk, hub_clk, apb_pclk. */
#define YUDI_GMU31_STAGE5_CLOCK_NAMES 0x7fu
#define YUDI_GMU31_STAGE5_CLOCK_COUNT 7u
/* vddcx, vdd. */
#define YUDI_GMU31_STAGE5_POWER_NAMES 0x3u
#define YUDI_GMU31_STAGE5_POWER_COUNT 2u

/* Extra facts stage5 observed. The v1 record keeps its own observed_mask. */
enum {
    YUDI_GMU31_STAGE5_OBS_RSCC = 1u << 0,
    YUDI_GMU31_STAGE5_OBS_PDC = 1u << 1,
    YUDI_GMU31_STAGE5_OBS_AO = 1u << 2,
    YUDI_GMU31_STAGE5_OBS_HFI_IRQ = 1u << 3,
    YUDI_GMU31_STAGE5_OBS_GPU_IRQ = 1u << 4,
    YUDI_GMU31_STAGE5_OBS_CLOCK_NAMES = 1u << 5,
    YUDI_GMU31_STAGE5_OBS_POWER_NAMES = 1u << 6,
    YUDI_GMU31_STAGE5_OBS_ALL = (1u << 7) - 1u
};

enum {
    YUDI_GMU31_STAGE5_OK = 0,
    /* NULL/version/size mismatch in the record or status argument. */
    YUDI_GMU31_STAGE5_ERR_INPUT = -1,
    /* The embedded v1 record failed; core_error carries that exact code. */
    YUDI_GMU31_STAGE5_ERR_CORE = -2,
    /* The tree produced more than one node for an ADT name. */
    YUDI_GMU31_STAGE5_ERR_AMBIGUOUS = -3,
    YUDI_GMU31_STAGE5_ERR_RSCC_MISSING = -4,
    YUDI_GMU31_STAGE5_ERR_PDC_MISSING = -5,
    YUDI_GMU31_STAGE5_ERR_AO_MISSING = -6,
    /* A window is empty, unaligned, wraps or is not the recorded window. */
    YUDI_GMU31_STAGE5_ERR_WINDOW = -7,
    YUDI_GMU31_STAGE5_ERR_IRQ_MISSING = -8,
    /* HFI/GPU/GMU interrupt is not the recorded ID. */
    YUDI_GMU31_STAGE5_ERR_IRQ_MISMATCH = -9,
    /* A required clock name is absent, or an unknown name was present. */
    YUDI_GMU31_STAGE5_ERR_CLOCK_NAMES = -10,
    YUDI_GMU31_STAGE5_ERR_POWER_NAMES = -11,
    /* An owning subsystem has not reported ready; see ready_missing. */
    YUDI_GMU31_STAGE5_ERR_OWNER_NOT_READY = -12
};

/* Raw facts read by the platform glue. All windows are 32-bit physical
 * addresses already translated through the arm-io ranges property. Clock and
 * power masks use the bit order documented above; *_unknown counts names the
 * firmware did not recognise (a nonzero count is an error, not a warning). */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t observed_mask;
    uint32_t ambiguous;
    YudiGmu31PlatformRecord core;
    uint32_t rscc_base;
    uint32_t rscc_size;
    uint32_t pdc_base;
    uint32_t pdc_size;
    uint32_t ao_base;
    uint32_t ao_size;
    uint32_t hfi_irq;
    uint32_t gpu_irq;
    uint32_t clock_name_mask;
    uint32_t clock_unknown;
    uint32_t power_name_mask;
    uint32_t power_unknown;
} YudiGmu31Stage5Record;

/* Derived result. missing_mask uses YUDI_GMU31_STAGE5_OBS_* for absent platform
 * facts and the ready bits shifted left by 8 in `ready_missing`. `prepared` is
 * 1 only for YUDI_GMU31_STAGE5_OK. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t missing_mask;
    int error;
    int core_error;
    uint32_t gmu_base;
    uint32_t gmu_size;
    uint32_t gpu_base;
    uint32_t gpu_size;
    uint32_t rscc_base;
    uint32_t rscc_size;
    uint32_t pdc_base;
    uint32_t pdc_size;
    uint32_t ao_base;
    uint32_t ao_size;
    uint32_t hfi_irq;
    uint32_t gpu_irq;
    uint32_t clock_name_mask;
    uint32_t power_name_mask;
    uint32_t ready_mask;
    uint32_t ready_missing;
    uint8_t prepared;
    uint8_t reserved[3];
} YudiGmu31Stage5Status;

/* Validate the record and fill the status. The status is always written so a
 * caller can log the exact reason; the return value repeats status->error. */
int yudi_gmu31_stage5_evaluate(const YudiGmu31Stage5Record *record,
                               YudiGmu31Stage5Status *out_status);

const char *yudi_gmu31_stage5_error_name(int error);

/* Owner bits that must all be reported before prepared may become 1. */
uint32_t yudi_gmu31_stage5_required_ready(void);

#ifdef __cplusplus
}
#endif
#endif
