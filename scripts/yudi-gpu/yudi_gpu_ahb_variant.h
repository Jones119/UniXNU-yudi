/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_GPU_AHB_VARIANT_H
#define YUDI_GPU_AHB_VARIANT_H

#include <stdint.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stage 16B/16D: why does gpu_cc_ahb_clk 0x911c refuse its bit0?
 *
 * Stage15 proved on hardware that the branch CBCR write path works (0x9008 and
 * 0x9150 hold bit0) and that BIT(31) is a live CLK_OFF status, yet 0x911c bit0
 * never sticks. This probe re-issues the 32-bit write twice, samples
 * 0/1/10/50/100/1000 us and restores the exact baseline word.
 *
 * 2026-12-10 session B19D3C1E: the former 8-bit and 16-bit variants of this
 * write hard-reset the SoC immediately after the 8-bit write. They were removed
 * here and must never be reintroduced; GPUCC registers are accessed 32-bit only.
 * Context registers 0x9120/0x912c/0x9148/0x93e8/0x9108/0x910c are read before
 * and after only. CLK_DIS bit22 is never set; a register whose baseline has it
 * set is not touched at all, and an existing bit0 owner is observed only.
 */

#define YUDI_AHB_VARIANT_REG 0x911cu
#define YUDI_AHB_VARIANT_ENABLE (1u << 0)
#define YUDI_AHB_VARIANT_CLK_DIS (1u << 22)
#define YUDI_AHB_VARIANT_CLK_OFF (1u << 31)

#define YUDI_AHB_VARIANT_SAMPLE_COUNT 6u
#define YUDI_AHB_VARIANT_CONTEXT_COUNT 6u

#define YUDI_AHB_VARIANT_OK 0
#define YUDI_AHB_VARIANT_INVALID (-22)
#define YUDI_AHB_VARIANT_RESTORE (-3)

typedef struct {
    uint32_t raw;
    int already_set;
    int force_off;

    uint32_t write_value;
    unsigned write_count;

    uint32_t first_after_write;
    unsigned sample_count;
    uint32_t sample_us[YUDI_AHB_VARIANT_SAMPLE_COUNT];
    uint32_t samples[YUDI_AHB_VARIANT_SAMPLE_COUNT];
    int repeat_stuck;

    uint32_t context_offsets[YUDI_AHB_VARIANT_CONTEXT_COUNT];
    uint32_t context_before[YUDI_AHB_VARIANT_CONTEXT_COUNT];
    uint32_t context_after[YUDI_AHB_VARIANT_CONTEXT_COUNT];
    unsigned context_changed;

    uint32_t after_restore;
    int restored;
} YudiAhbVariantResult;

/* Returns OK when the diagnostic completed (including "nothing stuck"),
 * INVALID for missing read/write/baseline guards, RESTORE when the exact
 * baseline word did not come back. Only 32-bit accesses are used. */
int yudi_gpu_ahb_variant_run(const YudiMmio *gpucc,
                             YudiAhbVariantResult *out);

/* Stage 16C: per-step observer for durable-log localization. It runs before
 * and after the 32-bit write group and once at baseline/restore, receives the
 * partial result and must not write. */
typedef enum {
    YUDI_AHB_VARIANT_STEP_ENTER = 0,    /* arguments accepted, no access yet */
    YUDI_AHB_VARIANT_STEP_BASELINE,     /* baseline word and context read */
    YUDI_AHB_VARIANT_STEP_REPEAT_BEFORE, /* about to issue the 32-bit writes */
    YUDI_AHB_VARIANT_STEP_REPEAT_AFTER,  /* six samples and restore done */
    YUDI_AHB_VARIANT_STEP_RESTORED,      /* final readback compared */
    YUDI_AHB_VARIANT_STEP_COUNT
} YudiAhbVariantStep;

typedef void (*YudiAhbVariantObserver)(void *ctx, unsigned step,
                                       const YudiAhbVariantResult *partial);

int yudi_gpu_ahb_variant_run_observed(const YudiMmio *gpucc,
                                      YudiAhbVariantObserver observer,
                                      void *observer_ctx,
                                      YudiAhbVariantResult *out);

#ifdef __cplusplus
}
#endif
#endif
