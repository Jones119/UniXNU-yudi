/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_measure.h"

#include <stddef.h>

typedef struct {
    const char *name;
    uint32_t sel;
} MeasureSource;

/* gpu_cc_debug_mux_sels from debugcc-waipio.c, in table order. */
static const MeasureSource kSources[] = {
    {"ahb", 0x16u},
    {"crc_ahb", 0x17u},
    {"cx_apb", 0x1au},
    {"cx_ff", 0x21u},
    {"cx_gmu", 0x1eu},
    {"cx_snoc_dvm", 0x1bu},
    {"cxo_aon", 0xbu},
    {"cxo", 0x1fu},
    {"demet", 0xdu},
    {"freq_measure", 0xcu},
    {"gx_ff", 0x13u},
    {"gx_gfx3d_rdvm", 0x15u},
    {"gx_gmu", 0x12u},
    {"gx_vsense", 0xfu},
    {"hub_aon", 0x2fu},
    {"hub_cx_int", 0x20u},
    {"memnoc_gfx", 0x22u},
    {"mnd1x_0_gfx3d", 0x29u},
    {"mnd1x_1_gfx3d", 0x2au},
    {"sleep", 0x1cu},
    {"measure_only_cx_gfx3d", 0x25u},
    {"measure_only_cx_gfx3d_slv", 0x26u},
    {"measure_only_gx_gfx3d", 0x0eu},
};

unsigned yudi_gpu_measure_source_count(void)
{
    return sizeof(kSources) / sizeof(kSources[0]);
}

const char *yudi_gpu_measure_source_name(unsigned index)
{
    return index < yudi_gpu_measure_source_count() ? kSources[index].name
                                                   : NULL;
}

int yudi_gpu_measure_source_sel(unsigned index, uint32_t *sel)
{
    if (!sel || index >= yudi_gpu_measure_source_count())
        return YUDI_GPU_MEASURE_INVALID;
    *sel = kSources[index].sel;
    return YUDI_GPU_MEASURE_OK;
}

static int valid_io(const YudiMmio *io)
{
    return io && io->read && io->write;
}

static void delay_us(const YudiMmio *io, uint32_t us)
{
    if (io->udelay)
        io->udelay(io->ctx, us);
}

static void update_bits(const YudiMmio *io, uint32_t offset, uint32_t mask,
                        uint32_t value)
{
    uint32_t merged = (io->read(io->ctx, offset) & ~mask) | (value & mask);
    io->write(io->ctx, offset, merged);
}

/* run_measurement and the rate formula follow clk-debug.c. */
static int run_measurement(const YudiMmio *gcc, uint32_t ticks,
                           unsigned *polls, uint32_t *count)
{
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                YUDI_GPU_MEASURE_CNT_EN, 0);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                YUDI_GPU_MEASURE_CLR_CNT, YUDI_GPU_MEASURE_CLR_CNT);
    delay_us(gcc, 1);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                YUDI_GPU_MEASURE_CLR_CNT, 0);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                YUDI_GPU_MEASURE_TERM_MASK, ticks);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                YUDI_GPU_MEASURE_CNT_EN, YUDI_GPU_MEASURE_CNT_EN);

    for (unsigned i = 0; i < YUDI_GPU_MEASURE_POLL_LIMIT; ++i) {
        uint32_t status = gcc->read(gcc->ctx, YUDI_GPU_MEASURE_GCC_MEASURE_STATUS);
        if (status & YUDI_GPU_MEASURE_CNT_DONE) {
            update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                        YUDI_GPU_MEASURE_CNT_EN, 0);
            /* Vendor run_measurement reads the final status only after
             * clearing CNT_EN; MEASURE_CNT is not guaranteed valid while
             * the enable bit is still set. */
            *count = gcc->read(gcc->ctx,
                               YUDI_GPU_MEASURE_GCC_MEASURE_STATUS) &
                     YUDI_GPU_MEASURE_COUNT_MASK;
            *polls = i + 1;
            return YUDI_GPU_MEASURE_OK;
        }
        delay_us(gcc, YUDI_GPU_MEASURE_POLL_US);
    }

    update_bits(gcc, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
                YUDI_GPU_MEASURE_CNT_EN, 0);
    return YUDI_GPU_MEASURE_TIMEOUT;
}

static int cbcr_writable_state(uint32_t value)
{
    return value & YUDI_GPU_MEASURE_CBCR_ENA;
}

static int restore(const YudiMmio *gpucc, const YudiMmio *gcc,
                   const YudiGpuMeasureResult *saved, YudiGpuMeasureResult *out)
{
    gpucc->write(gpucc->ctx, YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX,
                 saved->saved_debug_mux);
    gpucc->write(gpucc->ctx, YUDI_GPU_MEASURE_GPUCC_POSTDIV,
                 saved->saved_postdiv);
    /* Preserve all writable bits other than CBCR_ENA, never the live
     * CLK_OFF status bit. */
    update_bits(gpucc, YUDI_GPU_MEASURE_GPUCC_CBCR,
                YUDI_GPU_MEASURE_CBCR_ENA, saved->saved_cbcr);
    gcc->write(gcc->ctx, YUDI_GPU_MEASURE_GCC_DEBUG_MUX, saved->saved_gcc_mux);
    gcc->write(gcc->ctx, YUDI_GPU_MEASURE_GCC_POSTDIV,
               saved->saved_gcc_postdiv);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_DEBUG_CBCR,
                YUDI_GPU_MEASURE_CBCR_ENA, saved->saved_gcc_debug_cbcr);
    gcc->write(gcc->ctx, YUDI_GPU_MEASURE_GCC_MEASURE_CTL,
               saved->saved_measure_ctl);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR,
                YUDI_GPU_MEASURE_CBCR_ENA, saved->saved_xo_div4_cbcr);

    out->restored =
        gpucc->read(gpucc->ctx, YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX) ==
            saved->saved_debug_mux &&
        gpucc->read(gpucc->ctx, YUDI_GPU_MEASURE_GPUCC_POSTDIV) ==
            saved->saved_postdiv &&
        cbcr_writable_state(gpucc->read(
            gpucc->ctx, YUDI_GPU_MEASURE_GPUCC_CBCR)) ==
            cbcr_writable_state(saved->saved_cbcr) &&
        gcc->read(gcc->ctx, YUDI_GPU_MEASURE_GCC_DEBUG_MUX) ==
            saved->saved_gcc_mux &&
        gcc->read(gcc->ctx, YUDI_GPU_MEASURE_GCC_POSTDIV) ==
            saved->saved_gcc_postdiv &&
        cbcr_writable_state(gcc->read(
            gcc->ctx, YUDI_GPU_MEASURE_GCC_DEBUG_CBCR)) ==
            cbcr_writable_state(saved->saved_gcc_debug_cbcr) &&
        gcc->read(gcc->ctx, YUDI_GPU_MEASURE_GCC_MEASURE_CTL) ==
            saved->saved_measure_ctl &&
        cbcr_writable_state(gcc->read(
            gcc->ctx, YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR)) ==
            cbcr_writable_state(saved->saved_xo_div4_cbcr);
    return out->restored ? YUDI_GPU_MEASURE_OK : YUDI_GPU_MEASURE_RESTORE;
}

int yudi_gpu_measure_run(const YudiMmio *gpucc, const YudiMmio *gcc,
                         unsigned source, YudiGpuMeasureResult *out)
{
    YudiGpuMeasureResult saved;
    uint32_t sel;
    int rc;

    if (!valid_io(gpucc) || !valid_io(gcc) || !out)
        return YUDI_GPU_MEASURE_INVALID;
    if (yudi_gpu_measure_source_sel(source, &sel) != YUDI_GPU_MEASURE_OK)
        return YUDI_GPU_MEASURE_INVALID;

    saved.source = source;
    saved.source_sel = sel;
    saved.saved_debug_mux = gpucc->read(gpucc->ctx,
                                        YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX);
    saved.saved_postdiv = gpucc->read(gpucc->ctx,
                                      YUDI_GPU_MEASURE_GPUCC_POSTDIV);
    saved.saved_cbcr = gpucc->read(gpucc->ctx, YUDI_GPU_MEASURE_GPUCC_CBCR);
    saved.saved_gcc_mux = gcc->read(gcc->ctx, YUDI_GPU_MEASURE_GCC_DEBUG_MUX);
    saved.saved_gcc_postdiv = gcc->read(gcc->ctx,
                                        YUDI_GPU_MEASURE_GCC_POSTDIV);
    saved.saved_gcc_debug_cbcr = gcc->read(
        gcc->ctx, YUDI_GPU_MEASURE_GCC_DEBUG_CBCR);
    saved.saved_measure_ctl = gcc->read(gcc->ctx,
                                        YUDI_GPU_MEASURE_GCC_MEASURE_CTL);
    saved.saved_xo_div4_cbcr = gcc->read(gcc->ctx,
                                         YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR);

    *out = saved;
    out->raw_short = 0;
    out->raw_full = 0;
    out->rate_hz = 0;
    out->polls_short = 0;
    out->polls_full = 0;
    out->clock_off = 0;
    out->no_edges = 0;
    out->restored = 0;

    update_bits(gpucc, YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX,
                YUDI_GPU_MEASURE_GPUCC_SEL_MASK, sel);
    update_bits(gpucc, YUDI_GPU_MEASURE_GPUCC_POSTDIV,
                YUDI_GPU_MEASURE_POSTDIV_MASK,
                (YUDI_GPU_MEASURE_POSTDIV_VALUE - 1u));
    update_bits(gpucc, YUDI_GPU_MEASURE_GPUCC_CBCR,
                YUDI_GPU_MEASURE_CBCR_ENA, YUDI_GPU_MEASURE_CBCR_ENA);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_DEBUG_MUX,
                YUDI_GPU_MEASURE_GCC_SEL_MASK,
                YUDI_GPU_MEASURE_GCC_GPU_CC_SEL);
    /* gcc_debug_mux is the parent debug mux of gpu_cc_debug_mux. The vendor
     * enable_debug_clks() recursion enables its CBCR 0x72008 as well;
     * without it no edge reaches the GCC counter. */
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_POSTDIV,
                YUDI_GPU_MEASURE_POSTDIV_MASK,
                (YUDI_GPU_MEASURE_POSTDIV_VALUE - 1u));
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_DEBUG_CBCR,
                YUDI_GPU_MEASURE_CBCR_ENA, YUDI_GPU_MEASURE_CBCR_ENA);
    update_bits(gcc, YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR,
                YUDI_GPU_MEASURE_CBCR_ENA, YUDI_GPU_MEASURE_CBCR_ENA);

    rc = run_measurement(gcc, YUDI_GPU_MEASURE_TICKS_SHORT,
                         &out->polls_short, &out->raw_short);
    if (rc == YUDI_GPU_MEASURE_OK)
        rc = run_measurement(gcc, YUDI_GPU_MEASURE_TICKS_FULL,
                             &out->polls_full, &out->raw_full);

    int restore_rc = restore(gpucc, gcc, &saved, out);

    if (restore_rc != YUDI_GPU_MEASURE_OK)
        return restore_rc;
    if (rc != YUDI_GPU_MEASURE_OK)
        return rc;
    if (out->raw_short == 0 && out->raw_full == 0) {
        /* Both windows completed but no edge reached the counter. This is
         * a broken/off tap or a missing debug-branch enable, not the
         * vendor's equal-nonzero "clock is off" signature. */
        out->no_edges = 1;
        return YUDI_GPU_MEASURE_OK;
    }
    if (out->raw_short == out->raw_full) {
        out->clock_off = 1;
        return YUDI_GPU_MEASURE_OK;
    }
    out->rate_hz = ((((uint64_t)out->raw_full * 10ull) + 15ull) *
                    YUDI_GPU_MEASURE_REF_HZ) /
                   (((uint64_t)YUDI_GPU_MEASURE_TICKS_FULL * 10ull) + 35ull);
    /* get_mux_divs(): gpu_cc_debug_mux post_div_val=2 and its parent
     * gcc_debug_mux post_div_val=2. */
    out->rate_hz *= 4ull;
    return YUDI_GPU_MEASURE_OK;
}
