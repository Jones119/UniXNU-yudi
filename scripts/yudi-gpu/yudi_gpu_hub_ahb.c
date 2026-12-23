#include "yudi_gpu_hub_ahb.h"

#include <stddef.h>

#define CFG_SRC_DIV_MASK 0x1fu
#define CFG_SRC_SEL_MASK (0x7u << YUDI_HUB_AHB_RCG_CFG_SRC_SEL_SHIFT)
#define CFG_MODE_MASK (0x3u << 12)
#define CFG_WRITE_MASK \
    (CFG_SRC_DIV_MASK | CFG_SRC_SEL_MASK | CFG_MODE_MASK | \
     YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL)

static const uint32_t kSampleUs[YUDI_HUB_AHB_SAMPLE_COUNT] = {0u, 1u, 10u,
                                                              50u, 100u};

static uint32_t rd(const YudiMmio *io, uint32_t off)
{
    return io->read(io->ctx, off);
}

static void wr(const YudiMmio *io, uint32_t off, uint32_t value)
{
    io->write(io->ctx, off, value);
}

static void delay(const YudiMmio *io, uint32_t us)
{
    if (io->udelay)
        io->udelay(io->ctx, us);
}

static int valid(const YudiMmio *io)
{
    return io && io->read && io->write;
}

static int poll_update_clear(const YudiMmio *io)
{
    for (unsigned i = 0; i < YUDI_HUB_AHB_POLLS; ++i) {
        if (!(rd(io, YUDI_HUB_AHB_GPUCC_CMD) & YUDI_HUB_AHB_RCG_CMD_UPDATE))
            return YUDI_HUB_AHB_OK;
        delay(io, 1);
    }
    return YUDI_HUB_AHB_UPDATE_TIMEOUT;
}

static int poll_root_on(const YudiMmio *io)
{
    for (unsigned i = 0; i < YUDI_HUB_AHB_POLLS; ++i) {
        if (!(rd(io, YUDI_HUB_AHB_GPUCC_CMD) & YUDI_HUB_AHB_RCG_CMD_ROOT_OFF))
            return YUDI_HUB_AHB_OK;
        delay(io, 1);
    }
    return YUDI_HUB_AHB_ROOT_TIMEOUT;
}

static int pulse_update(const YudiMmio *io)
{
    const uint32_t cmd = rd(io, YUDI_HUB_AHB_GPUCC_CMD);
    wr(io, YUDI_HUB_AHB_GPUCC_CMD, cmd | YUDI_HUB_AHB_RCG_CMD_UPDATE);
    return poll_update_clear(io);
}

/* Restore 0x93ec/0x93f0/0x911c exactly. 0x9430 is read-only and hardware
 * owned, so it is logged but excluded from the verdict. */
static int restore(const YudiMmio *io, const YudiHubAhbResult *saved,
                   YudiHubAhbResult *out)
{
    if (saved->ahb_ours) {
        /* 0x911c bit31 is live CLK_OFF status: restore and compare only the
         * software-owned enable bit, like the measurement CBCRs. */
        const uint32_t cur = rd(io, YUDI_HUB_AHB_GPUCC_BRANCH);
        wr(io, YUDI_HUB_AHB_GPUCC_BRANCH,
           (cur & ~YUDI_HUB_AHB_BRANCH_ENABLE) |
               (saved->branch_before & YUDI_HUB_AHB_BRANCH_ENABLE));
    }

    const uint32_t cmd = rd(io, YUDI_HUB_AHB_GPUCC_CMD);
    wr(io, YUDI_HUB_AHB_GPUCC_CMD, cmd & ~YUDI_HUB_AHB_RCG_CMD_ROOT_EN);
    wr(io, YUDI_HUB_AHB_GPUCC_CFG, saved->cfg_before);
    (void)pulse_update(io);
    wr(io, YUDI_HUB_AHB_GPUCC_CMD, saved->cmd_before);

    out->cmd_after = rd(io, YUDI_HUB_AHB_GPUCC_CMD);
    out->cfg_after = rd(io, YUDI_HUB_AHB_GPUCC_CFG);
    out->div_after = rd(io, YUDI_HUB_AHB_GPUCC_DIV);
    out->branch_after = rd(io, YUDI_HUB_AHB_GPUCC_BRANCH);
    out->restored = out->cmd_after == saved->cmd_before &&
                    out->cfg_after == saved->cfg_before &&
                    (out->branch_after & YUDI_HUB_AHB_BRANCH_ENABLE) ==
                        (saved->branch_before & YUDI_HUB_AHB_BRANCH_ENABLE);
    return out->restored ? YUDI_HUB_AHB_OK : YUDI_HUB_AHB_RESTORE;
}

int yudi_gpu_hub_ahb_run_observed(const YudiMmio *gpucc,
                                  YudiHubAhbMeasure measure, void *measure_ctx,
                                  YudiHubAhbObserver observer, void *observer_ctx,
                                  YudiHubAhbResult *out)
{
    YudiHubAhbResult saved;
    int result = YUDI_HUB_AHB_OK;

    if (!valid(gpucc) || !measure || !out)
        return YUDI_HUB_AHB_INVALID;

    saved.cmd_before = rd(gpucc, YUDI_HUB_AHB_GPUCC_CMD);
    saved.cfg_before = rd(gpucc, YUDI_HUB_AHB_GPUCC_CFG);
    saved.div_before = rd(gpucc, YUDI_HUB_AHB_GPUCC_DIV);
    saved.branch_before = rd(gpucc, YUDI_HUB_AHB_GPUCC_BRANCH);

    *out = saved;
    out->root_rc = YUDI_HUB_AHB_OK;
    out->configure_rc = YUDI_HUB_AHB_OK;
    out->div_nonzero_observed = 0;
    out->cfg_programmed = 0;
    out->cmd_after_cfg = 0;
    out->div_after_rcg = 0;
    out->ahb_ours = !(saved.branch_before & YUDI_HUB_AHB_BRANCH_ENABLE);
    out->ahb_write_count = 0;
    out->branch_write_value = 0;
    out->sample_count = 0;
    out->ahb_held = 0;
    out->cmd_after = 0;
    out->cfg_after = 0;
    out->div_after = 0;
    out->branch_after = 0;
    out->restored = 0;

    out->rate_before_rc = measure(measure_ctx, YUDI_HUB_AHB_SOURCE_AHB,
                                  &out->rate_before_hz);
    if (out->rate_before_rc)
        out->rate_before_hz = 0;

    /* clk_rcg2_enable(): force root, configure the stashed row, clear force. */
    {
        const uint32_t cmd = rd(gpucc, YUDI_HUB_AHB_GPUCC_CMD);
        wr(gpucc, YUDI_HUB_AHB_GPUCC_CMD,
           cmd | YUDI_HUB_AHB_RCG_CMD_ROOT_EN);
    }
    out->root_rc = poll_root_on(gpucc);
    if (out->root_rc) {
        result = out->root_rc;
        goto out_restore;
    }

    out->cfg_programmed =
        (rd(gpucc, YUDI_HUB_AHB_GPUCC_CFG) & ~CFG_WRITE_MASK) |
        YUDI_HUB_AHB_RCG_PRE_DIV_150M |
        (YUDI_HUB_AHB_RCG_SRC_GPLL0_DIV
         << YUDI_HUB_AHB_RCG_CFG_SRC_SEL_SHIFT) |
        YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL;
    wr(gpucc, YUDI_HUB_AHB_GPUCC_CFG, out->cfg_programmed);
    out->configure_rc = pulse_update(gpucc);
    out->cmd_after_cfg = rd(gpucc, YUDI_HUB_AHB_GPUCC_CMD);
    out->div_after_rcg = rd(gpucc, YUDI_HUB_AHB_GPUCC_DIV);
    if (out->configure_rc) {
        result = out->configure_rc;
        goto out_restore;
    }
    /* Record only the raw factual observation; 0x9430 != 0 is NOT proof that
     * the HUB RCG row took effect (stage12 measured 150 MHz with 0x9430 == 0). */
    out->div_nonzero_observed = out->div_after_rcg != 0;

    {
        const uint32_t cmd = rd(gpucc, YUDI_HUB_AHB_GPUCC_CMD);
        wr(gpucc, YUDI_HUB_AHB_GPUCC_CMD,
           cmd & ~YUDI_HUB_AHB_RCG_CMD_ROOT_EN);
    }

    out->rate_after_rcg_rc = measure(measure_ctx, YUDI_HUB_AHB_SOURCE_AHB,
                                     &out->rate_after_rcg_hz);
    if (out->rate_after_rcg_rc)
        out->rate_after_rcg_hz = 0;

    if (out->ahb_ours) {
        out->branch_write_value =
            saved.branch_before | YUDI_HUB_AHB_BRANCH_ENABLE;
        wr(gpucc, YUDI_HUB_AHB_GPUCC_BRANCH, out->branch_write_value);
        ++out->ahb_write_count;
        for (unsigned i = 0; i < YUDI_HUB_AHB_SAMPLE_COUNT; ++i) {
            if (i)
                delay(gpucc, kSampleUs[i] - kSampleUs[i - 1u]);
            out->sample_us[i] = kSampleUs[i];
            out->samples[i] = rd(gpucc, YUDI_HUB_AHB_GPUCC_BRANCH);
            ++out->sample_count;
        }
        out->ahb_held =
            (out->samples[YUDI_HUB_AHB_SAMPLE_COUNT - 1u] &
             YUDI_HUB_AHB_BRANCH_ENABLE) != 0;
    } else {
        /* An existing request belongs to another owner: observe, don't touch. */
        out->sample_us[0] = 0;
        out->samples[0] = saved.branch_before;
        out->sample_count = 1;
        out->ahb_held = (saved.branch_before & YUDI_HUB_AHB_BRANCH_ENABLE) != 0;
    }

    /* Failure-point observer: RCG row still programmed, bit0 already written,
     * restore not yet attempted. */
    if (observer)
        observer(observer_ctx, out);

    out->rate_after_ahb_rc = measure(measure_ctx, YUDI_HUB_AHB_SOURCE_AHB,
                                     &out->rate_after_ahb_hz);
    if (out->rate_after_ahb_rc)
        out->rate_after_ahb_hz = 0;

out_restore:
    {
        const int restore_rc = restore(gpucc, out, out);
        if (restore_rc)
            result = restore_rc;
    }
    return result;
}

int yudi_gpu_hub_ahb_run(const YudiMmio *gpucc, YudiHubAhbMeasure measure,
                         void *measure_ctx, YudiHubAhbResult *out)
{
    return yudi_gpu_hub_ahb_run_observed(gpucc, measure, measure_ctx, NULL,
                                         NULL, out);
}
