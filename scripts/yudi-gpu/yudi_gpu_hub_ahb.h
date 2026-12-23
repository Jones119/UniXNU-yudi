/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_GPU_HUB_AHB_H
#define YUDI_GPU_HUB_AHB_H

#include <stdint.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Source-level facts from the pinned yudi kernel 202c7eaa:
 *
 *   gpucc-waipio.c
 *     gpu_cc_hub_clk_src      clk_rcg2  cmd_rcgr 0x93ec, hid_width 5,
 *                                      table 150/240/300 MHz from GPLL0,
 *                                      enable_safe_config + HW_CLK_CTRL_MODE
 *     gpu_cc_hub_ahb_div_clk_src clk_regmap_div_ro  0x9430 width 4
 *     gpu_cc_ahb_clk          clk_branch2 0x911c bit0,
 *                                      halt_check BRANCH_HALT_DELAY
 *     gpu_cc_ahb_clk.parent = gpu_cc_hub_ahb_div_clk_src
 *
 * clk-rcg.h F(f,s,h,m,n) stores pre_div = 2*h-1, so the 150 MHz row
 * (P_GPLL0_OUT_MAIN_DIV, h=2) is raw 3 and divides by 4. clk_rcg2_enable()
 * force-roots the RCG, configures the stashed row, then clears force root.
 * A1 already wrote that row once, yet 0x9430 and 0x911c bit0 both read 0; the
 * stage11 measurement chain showed the ahb tap still at the 19.2 MHz CXO
 * rate, which is what a parked safe-CXO RCG looks like.
 *
 * Stage 12 therefore changes one thing: program the 150 MHz row again and
 * observe (a) whether the read-only divider becomes valid and (b) whether
 * the ahb debug tap moves off 19.2 MHz. Only then does it request the AHB
 * branch and sample its readback. Every written register is restored, and
 * the read-only divider is reported but never treated as restored state.
 */

#define YUDI_HUB_AHB_GPUCC_CMD 0x93ecu
#define YUDI_HUB_AHB_GPUCC_CFG 0x93f0u
#define YUDI_HUB_AHB_GPUCC_DIV 0x9430u
#define YUDI_HUB_AHB_GPUCC_BRANCH 0x911cu

#define YUDI_HUB_AHB_RCG_CMD_UPDATE (1u << 0)
#define YUDI_HUB_AHB_RCG_CMD_ROOT_EN (1u << 1)
#define YUDI_HUB_AHB_RCG_CMD_ROOT_OFF (1u << 31)
#define YUDI_HUB_AHB_RCG_CFG_SRC_SEL_SHIFT 8
#define YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL (1u << 20)
#define YUDI_HUB_AHB_RCG_SRC_GPLL0_DIV 6u
#define YUDI_HUB_AHB_RCG_PRE_DIV_150M 3u
#define YUDI_HUB_AHB_RCG_HID_WIDTH 5u
#define YUDI_HUB_AHB_POLLS 500u

#define YUDI_HUB_AHB_BRANCH_ENABLE (1u << 0)
#define YUDI_HUB_AHB_BRANCH_CLK_OFF (1u << 31)
#define YUDI_HUB_AHB_SAMPLE_COUNT 5u
#define YUDI_HUB_AHB_HALT_DELAY_US 10u

#define YUDI_HUB_AHB_SOURCE_AHB 1u

#define YUDI_HUB_AHB_OK 0
#define YUDI_HUB_AHB_INVALID (-22)
#define YUDI_HUB_AHB_RESTORE (-3)
#define YUDI_HUB_AHB_UPDATE_TIMEOUT (-16)
#define YUDI_HUB_AHB_ROOT_TIMEOUT (-17)

typedef int (*YudiHubAhbMeasure)(void *ctx, unsigned source, uint64_t *hz);

typedef struct {
    uint32_t cmd_before;
    uint32_t cfg_before;
    uint32_t div_before;
    uint32_t branch_before;

    int rate_before_rc;
    uint64_t rate_before_hz;

    int root_rc;
    int configure_rc;
    /* Observational only: 1 when read-only 0x9430 read non-zero after CFG.
     * Not proof that the RCG row took effect (stage12 measured 150 MHz with
     * 0x9430 still 0; diting never reads 0x9430). */
    int div_nonzero_observed;
    uint32_t cfg_programmed;
    uint32_t cmd_after_cfg;
    uint32_t div_after_rcg;

    int rate_after_rcg_rc;
    uint64_t rate_after_rcg_hz;

    int ahb_ours;
    unsigned ahb_write_count;
    uint32_t branch_write_value;
    unsigned sample_count;
    uint32_t sample_us[YUDI_HUB_AHB_SAMPLE_COUNT];
    uint32_t samples[YUDI_HUB_AHB_SAMPLE_COUNT];
    int ahb_held;

    int rate_after_ahb_rc;
    uint64_t rate_after_ahb_hz;

    uint32_t cmd_after;
    uint32_t cfg_after;
    uint32_t div_after;
    uint32_t branch_after;
    int restored;
} YudiHubAhbResult;

/* Baseline tap measurement, HUB RCG 150 MHz row, bounded ROOT_OFF/UPDATE
 * polls, one AHB bit0 request with five readbacks, a second tap measurement
 * and an exact restore of 0x93ec/0x93f0/0x911c. The read-only 0x9430 divider
 * is logged but never written. `measure` runs the already host-tested
 * measurement module (source 1 = ahb); its failures are recorded, not fatal.
 * Returns OK when the diagnostic completed, even if the branch did not hold,
 * because "did not hold" is the result. Timeouts and restore mismatches are
 * returned explicitly after the restore attempt. */
int yudi_gpu_hub_ahb_run(const YudiMmio *gpucc, YudiHubAhbMeasure measure,
                         void *measure_ctx, YudiHubAhbResult *out);

/* Stage 14: optional failure-point observer. It runs exactly once, after the
 * five bit0 readbacks and before the post-AHB tap measurement and the
 * restore, so an audit taken there sees the state in which the branch request
 * was refused (RCG row still programmed, bit0 write already issued). The
 * observer must not write. `run` is the NULL-observer wrapper. */
typedef void (*YudiHubAhbObserver)(void *ctx, const YudiHubAhbResult *partial);

int yudi_gpu_hub_ahb_run_observed(const YudiMmio *gpucc,
                                  YudiHubAhbMeasure measure, void *measure_ctx,
                                  YudiHubAhbObserver observer, void *observer_ctx,
                                  YudiHubAhbResult *out);

#ifdef __cplusplus
}
#endif
#endif
