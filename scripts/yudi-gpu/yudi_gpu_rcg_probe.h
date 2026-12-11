/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_GPU_RCG_PROBE_H
#define YUDI_GPU_RCG_PROBE_H

#include <stdint.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stage 16A: program the GMU and XO RCGs as single-variable rows and verify
 * them with the already hardware-validated measurement chain.
 *
 * Sources (pinned yudi kernel 202c7eaa, gpucc-waipio.c):
 *   gpu_cc_gmu_clk_src clk_rcg2 cmd_rcgr 0x9318, CFG 0x931c, hid_width 5,
 *     enable_safe_config + HW_CLK_CTRL_MODE
 *     table: 19.2 MHz (BI_TCXO, h=1), 200 MHz (GPLL0_OUT_MAIN_DIV, h=1.5),
 *            500 MHz (GPU_CC_PLL1_OUT_MAIN, /2)
 *     parent_map_1: BI_TCXO=0, PLL0=1, PLL1=3, GPLL0=5, GPLL0_DIV=6
 *   gpu_cc_xo_clk_src clk_rcg2 cmd_rcgr 0x9010, CFG 0x9014,
 *     parent_map_3: BI_TCXO=0 only, single 19.2 MHz row
 *   F() stores pre_div = 2h-1, so GMU 200 MHz = raw 2 (/3), src 6;
 *   XO 19.2 MHz = raw 1 (/2), src 0; both keep HW_CLK_CTRL.
 *   The parent is gpll0_out_main_div = 300 MHz (stage11 measured out_main
 *   600,001,336 Hz), so the GMU row should read 300*2/3 = 200 MHz.
 *
 * The probe writes only the two RCG cmd/cfg pairs, never a branch, BCR,
 * GDSC, PLL or GX register, and restores every written word exactly.
 */

#define YUDI_RCG_PROBE_GMU_CMD 0x9318u
#define YUDI_RCG_PROBE_GMU_CFG 0x931cu
#define YUDI_RCG_PROBE_XO_CMD 0x9010u
#define YUDI_RCG_PROBE_XO_CFG 0x9014u

#define YUDI_RCG_PROBE_GMU_PRE_DIV 2u /* F(200 MHz, GPLL0_DIV, 1.5) */
#define YUDI_RCG_PROBE_GMU_SRC 6u
#define YUDI_RCG_PROBE_XO_PRE_DIV 1u /* F(19.2 MHz, BI_TCXO, 1) */
#define YUDI_RCG_PROBE_XO_SRC 0u

#define YUDI_RCG_PROBE_CMD_UPDATE (1u << 0)
#define YUDI_RCG_PROBE_CMD_ROOT_EN (1u << 1)
#define YUDI_RCG_PROBE_CMD_ROOT_OFF (1u << 31)
#define YUDI_RCG_PROBE_CFG_SRC_DIV_MASK 0x1fu
#define YUDI_RCG_PROBE_CFG_SRC_SEL_SHIFT 8
#define YUDI_RCG_PROBE_CFG_SRC_SEL_MASK (0x7u << 8)
#define YUDI_RCG_PROBE_CFG_MODE_MASK (0x3u << 12)
#define YUDI_RCG_PROBE_CFG_HW_CLK_CTRL (1u << 20)
#define YUDI_RCG_PROBE_CFG_WRITE_MASK                                  \
    (YUDI_RCG_PROBE_CFG_SRC_DIV_MASK | YUDI_RCG_PROBE_CFG_SRC_SEL_MASK | \
     YUDI_RCG_PROBE_CFG_MODE_MASK | YUDI_RCG_PROBE_CFG_HW_CLK_CTRL)

#define YUDI_RCG_PROBE_POLLS 500u

/* Measurement-chain source indices (yudi_gpu_measure.c kSources order), not
 * the hardware select values. cxo=7 (sel 0x1f), cx_gmu=4 (sel 0x1e) and
 * gx_gmu=12 (sel 0x12); passing the select values instead made the two
 * out-of-range lookups return INVALID and measured the wrong gx_gmu source. */
#define YUDI_RCG_PROBE_SRC_GX_GMU 12u
#define YUDI_RCG_PROBE_SRC_CX_GMU 4u
#define YUDI_RCG_PROBE_SRC_CXO 7u

#define YUDI_RCG_PROBE_OK 0
#define YUDI_RCG_PROBE_INVALID (-22)
#define YUDI_RCG_PROBE_RESTORE (-3)
#define YUDI_RCG_PROBE_UPDATE_TIMEOUT (-16)
#define YUDI_RCG_PROBE_ROOT_TIMEOUT (-17)

typedef int (*YudiRcgProbeMeasure)(void *ctx, unsigned source, uint64_t *hz);

typedef struct {
    uint32_t cmd_before;
    uint32_t cfg_before;
    int root_rc;
    int cfg_rc;
    uint32_t cfg_programmed;
    uint32_t cmd_after_program;
    uint32_t cfg_after_program;
} YudiRcgProbeRow;

typedef struct {
    YudiRcgProbeRow gmu;
    YudiRcgProbeRow xo;

    int rate_before_rc;
    uint64_t cxo_before_hz;
    uint64_t cx_gmu_before_hz;
    uint64_t gx_gmu_before_hz;

    int rate_gmu_rc;
    uint64_t cx_gmu_after_hz;
    int rate_xo_rc;
    uint64_t cxo_after_hz;

    uint32_t gmu_cmd_restored;
    uint32_t gmu_cfg_restored;
    uint32_t xo_cmd_restored;
    uint32_t xo_cfg_restored;
    int restored;
} YudiRcgProbeResult;

/* Stage 16C: per-step observer used to localize a probe that resets the SoC.
 * It runs after the named step completed and before the next write, receives
 * the partial result and must not write. A step is notified even when its
 * bounded poll timed out, so the last durable marker names the failing write.
 */
typedef enum {
    YUDI_RCG_PROBE_STEP_ENTER = 0,   /* arguments accepted, no access yet */
    YUDI_RCG_PROBE_STEP_BASELINE,    /* baseline taps done, no write yet */
    YUDI_RCG_PROBE_STEP_GMU_ROOT,    /* GMU ROOT_EN write and poll done */
    YUDI_RCG_PROBE_STEP_GMU_CFG,     /* GMU cfg row written and read back */
    YUDI_RCG_PROBE_STEP_GMU_PROGRAMMED, /* GMU update/root sequence done */
    YUDI_RCG_PROBE_STEP_GMU_MEASURED,   /* cx_gmu tap after the GMU row */
    YUDI_RCG_PROBE_STEP_XO_ROOT,     /* XO ROOT_EN write and poll done */
    YUDI_RCG_PROBE_STEP_XO_CFG,      /* XO cfg row written and read back */
    YUDI_RCG_PROBE_STEP_XO_PROGRAMMED, /* XO update/root sequence done */
    YUDI_RCG_PROBE_STEP_XO_MEASURED, /* cxo tap after the XO row */
    YUDI_RCG_PROBE_STEP_BEFORE_RESTORE, /* about to write the saved words */
    YUDI_RCG_PROBE_STEP_RESTORED,    /* both rows read back and compared */
    YUDI_RCG_PROBE_STEP_COUNT
} YudiRcgProbeStep;

typedef void (*YudiRcgProbeObserver)(void *ctx, unsigned step,
                                     const YudiRcgProbeResult *partial);

/* Run the baseline taps, the GMU 200 MHz row, the XO 19.2 MHz row and the
 * exact restore. Returns OK when the diagnostic completed even if a tap did
 * not move; INVALID for missing arguments/callbacks; RESTORE on a readback
 * mismatch; the two timeout codes when a bounded poll failed (the function
 * still restores). `observer` may be NULL. */
int yudi_gpu_rcg_probe_run_observed(const YudiMmio *gpucc,
                                    YudiRcgProbeMeasure measure,
                                    void *measure_ctx,
                                    YudiRcgProbeObserver observer,
                                    void *observer_ctx,
                                    YudiRcgProbeResult *out);

/* NULL-observer wrapper. */
int yudi_gpu_rcg_probe_run(const YudiMmio *gpucc, YudiRcgProbeMeasure measure,
                           void *measure_ctx, YudiRcgProbeResult *out);

#ifdef __cplusplus
}
#endif
#endif
