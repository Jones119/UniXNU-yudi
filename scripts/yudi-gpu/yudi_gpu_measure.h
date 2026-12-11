/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GPUCC clock measurement chain for yudi/SM8475.
 *
 * Sources: Xiaomi yudi-t-oss 202c7eaa drivers/clk/qcom/{clk-debug.c,
 * debugcc-waipio.c}. The device stock FDT binds the debugcc node with
 * "qcom,waipio-debugcc", so these select values are the ones the stock
 * kernel uses on this board. The module writes only the debug muxes, the
 * post dividers, the measurement branches and the GCC measurement counter;
 * it never touches PLL, BCR, GDSC or GX state, and restores every saved
 * register on all paths. CBCR bit31 is live CLK_OFF status, so restore and
 * verification cover only CBCR_ENA (bit0); the other plain mux/divider/ctl
 * registers are restored whole. A measured rate is evidence only after the
 * positive control (cxo) reports its nominal frequency on real hardware.
 */
#ifndef YUDI_GPU_MEASURE_H
#define YUDI_GPU_MEASURE_H

#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_GPU_MEASURE_OK = 0,
    YUDI_GPU_MEASURE_INVALID = -1,
    YUDI_GPU_MEASURE_TIMEOUT = -2,
    YUDI_GPU_MEASURE_RESTORE = -3
};

#define YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX 0x9564u
#define YUDI_GPU_MEASURE_GPUCC_POSTDIV 0x9270u
#define YUDI_GPU_MEASURE_GPUCC_CBCR 0x9274u
#define YUDI_GPU_MEASURE_GCC_DEBUG_MUX 0x72000u
#define YUDI_GPU_MEASURE_GCC_POSTDIV 0x72004u
#define YUDI_GPU_MEASURE_GCC_DEBUG_CBCR 0x72008u
#define YUDI_GPU_MEASURE_GCC_MEASURE_CTL 0x72038u
#define YUDI_GPU_MEASURE_GCC_MEASURE_STATUS 0x7203cu
#define YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR 0x7200cu

#define YUDI_GPU_MEASURE_CBCR_ENA 1u
#define YUDI_GPU_MEASURE_CBCR_CLK_OFF (1u << 31)

#define YUDI_GPU_MEASURE_GPUCC_SEL_MASK 0xffu
#define YUDI_GPU_MEASURE_POSTDIV_MASK 0xfu
#define YUDI_GPU_MEASURE_POSTDIV_VALUE 2u
#define YUDI_GPU_MEASURE_GCC_SEL_MASK 0x3ffu
#define YUDI_GPU_MEASURE_GCC_GPU_CC_SEL 0x16eu

#define YUDI_GPU_MEASURE_CNT_EN (1u << 20)
#define YUDI_GPU_MEASURE_CLR_CNT (1u << 21)
#define YUDI_GPU_MEASURE_CNT_DONE (1u << 25)
#define YUDI_GPU_MEASURE_TERM_MASK 0xfffffu
#define YUDI_GPU_MEASURE_COUNT_MASK 0x1ffffffu

#define YUDI_GPU_MEASURE_TICKS_SHORT 0x1000u
#define YUDI_GPU_MEASURE_TICKS_FULL 0x20000u
#define YUDI_GPU_MEASURE_REF_HZ 4800000ull
/* 4000 * 25us bounds the completion wait at 100ms, as the plan requires. */
#define YUDI_GPU_MEASURE_POLL_LIMIT 4000u
#define YUDI_GPU_MEASURE_POLL_US 25u

typedef struct {
    unsigned source;
    uint32_t source_sel;
    uint32_t saved_debug_mux;
    uint32_t saved_postdiv;
    uint32_t saved_cbcr;
    uint32_t saved_gcc_mux;
    uint32_t saved_gcc_postdiv;
    uint32_t saved_gcc_debug_cbcr;
    uint32_t saved_measure_ctl;
    uint32_t saved_xo_div4_cbcr;
    uint32_t raw_short;
    uint32_t raw_full;
    uint64_t rate_hz;
    unsigned polls_short;
    unsigned polls_full;
    int clock_off;
    int no_edges;
    int restored;
} YudiGpuMeasureResult;

/* Fixed read-only source table taken from gpu_cc_debug_mux_sels. */
unsigned yudi_gpu_measure_source_count(void);
const char *yudi_gpu_measure_source_name(unsigned index);
int yudi_gpu_measure_source_sel(unsigned index, uint32_t *sel);

/* Measure one GPUCC source through the GCC counter and restore the eight
 * saved registers (GPUCC mux/postdiv/CBCR, GCC mux/postdiv/debug CBCR,
 * measure ctl, XO/4 CBCR). `gpucc` must address the GPUCC window (offsets
 * above are full-window), `gcc` the GCC window. Both need read, write and
 * udelay. The returned rate includes both post dividers (factor 4). */
int yudi_gpu_measure_run(const YudiMmio *gpucc, const YudiMmio *gcc,
                         unsigned source, YudiGpuMeasureResult *out);

#ifdef __cplusplus
}
#endif
#endif
