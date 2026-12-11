/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_GPU_BRANCH_PROBE_H
#define YUDI_GPU_BRANCH_PROBE_H

#include <stdint.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Stage 15: decide what "0x911c bit0 does not hold" actually means.
 *
 * Sources (pinned yudi kernel 202c7eaa):
 *   gpucc-waipio.c gpu_cc_freq_measure_clk 0x9008: clk_branch2, BRANCH_HALT,
 *     parent gpu_cc_xo_div_clk_src (always-on XO domain), measurement only
 *   gpucc-waipio.c gpu_cc_memnoc_gfx_clk 0x9150: clk_branch2, BRANCH_HALT,
 *     observed running at 600 MHz with bit0=0
 *   gpucc-waipio.c gpu_cc_ahb_clk 0x911c: clk_branch2, BRANCH_HALT_DELAY,
 *     observed running at 150 MHz with bit0=0
 *   gpucc-waipio.c gpu_cc_gx_gmu_clk 0x90bc: reference, currently
 *     CLK_OFF=1 (GX clock off)
 *   clk-branch.c BRANCH_CLK_OFF is BIT(31), a live status; BRANCH_HALT_DELAY
 *     never polls it, so a non-sticky bit0 can coexist with a running clock.
 *
 * The probe therefore does not try to "make AHB work". It writes bit0 to the
 * freq_measure control first; only if that bit holds (proving branch CBCR
 * writes and the CLK_OFF status are real in this state) does it touch the two
 * hardware-managed branches. Every channel is restored to its exact baseline
 * value. A channel whose baseline has CLK_DIS (BIT(22)) set is never written,
 * and every write value is masked so BIT(22) can never be set.
 */

#define YUDI_BRANCH_PROBE_FREQ_MEASURE 0x9008u
#define YUDI_BRANCH_PROBE_MEMNOC_GFX 0x9150u
#define YUDI_BRANCH_PROBE_AHB 0x911cu
#define YUDI_BRANCH_PROBE_GX_GMU 0x90bcu

#define YUDI_BRANCH_PROBE_ENABLE (1u << 0)
#define YUDI_BRANCH_PROBE_CLK_DIS (1u << 22)
#define YUDI_BRANCH_PROBE_CLK_OFF (1u << 31)

#define YUDI_BRANCH_PROBE_SAMPLE_COUNT 5u
#define YUDI_BRANCH_PROBE_RESTORE_POLLS 100u

#define YUDI_BRANCH_PROBE_OK 0
#define YUDI_BRANCH_PROBE_INVALID (-22)
#define YUDI_BRANCH_PROBE_RESTORE (-3)

typedef struct {
    uint32_t offset;

    uint32_t raw;
    int already_set;  /* baseline bit0 was already 1: observe, never write */
    int force_off;    /* baseline CLK_DIS set: refuse to write this channel */
    int probed;       /* bit0 was written and sampled */

    uint32_t write_value;
    unsigned write_count;
    unsigned sample_count;
    uint32_t sample_us[YUDI_BRANCH_PROBE_SAMPLE_COUNT];
    uint32_t samples[YUDI_BRANCH_PROBE_SAMPLE_COUNT];
    int stuck;          /* bit0 still 1 at the last sample */
    int clk_off_before; /* BIT(31) in raw */
    int clk_off_held;   /* BIT(31) at the last sample */

    uint32_t after_restore;
    int clk_off_restored; /* BIT(31) after the bounded restore wait */
    int restored;         /* bit0 matches raw; BIT(31) is not required */
} YudiBranchProbeChannel;

typedef struct {
    uint32_t gx_gmu_raw; /* read-only reference: CLK_OFF=1 means GX off */
    int gx_gmu_clk_off;

    int control_ok; /* freq_measure stuck and CLK_OFF went 1 -> 0 */
    int aborted;    /* control invalid/failed: later channels untouched */

    YudiBranchProbeChannel freq;
    YudiBranchProbeChannel memnoc;
    YudiBranchProbeChannel ahb;
} YudiBranchProbeResult;

/* Run the control and, when it holds, the two hardware-managed branches.
 * Returns OK when the diagnostic completed, even when a branch refuses bit0,
 * because "refused" is the result. INVALID for missing callbacks/arguments;
 * RESTORE when a channel did not return to its baseline enable bit after the
 * exact restore write (all remaining channels are still restored). */
int yudi_gpu_branch_probe_run(const YudiMmio *gpucc,
                              YudiBranchProbeResult *out);

#ifdef __cplusplus
}
#endif
#endif
