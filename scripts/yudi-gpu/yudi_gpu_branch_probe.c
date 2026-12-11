#include "yudi_gpu_branch_probe.h"

#include <stddef.h>

static const uint32_t kSampleUs[YUDI_BRANCH_PROBE_SAMPLE_COUNT] = {0u, 1u, 10u,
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

static void clear_channel(YudiBranchProbeChannel *c, uint32_t offset)
{
    c->offset = offset;
    c->raw = 0;
    c->already_set = 0;
    c->force_off = 0;
    c->probed = 0;
    c->write_value = 0;
    c->write_count = 0;
    c->sample_count = 0;
    c->stuck = 0;
    c->clk_off_before = 0;
    c->clk_off_held = 0;
    c->after_restore = 0;
    c->clk_off_restored = 0;
    c->restored = 0;
}

/* Wait, bounded, for the live CLK_OFF bit to return to its baseline value.
 * BRANCH_HALT_DELAY branches may never implement it, so this only feeds the
 * log and never decides `restored`. */
static uint32_t wait_restore(const YudiMmio *io, uint32_t off, uint32_t raw)
{
    uint32_t value = rd(io, off);
    for (unsigned i = 0; i < YUDI_BRANCH_PROBE_RESTORE_POLLS; ++i) {
        if (((value ^ raw) & YUDI_BRANCH_PROBE_CLK_OFF) == 0)
            break;
        delay(io, 1);
        value = rd(io, off);
    }
    return value;
}

static int probe_channel(const YudiMmio *io, uint32_t off,
                         YudiBranchProbeChannel *c)
{
    clear_channel(c, off);
    c->raw = rd(io, off);
    c->clk_off_before = (c->raw & YUDI_BRANCH_PROBE_CLK_OFF) != 0;

    /* CLK_DIS would force the branch off; never turn it on by accident. */
    if (c->raw & YUDI_BRANCH_PROBE_CLK_DIS) {
        c->force_off = 1;
        return YUDI_BRANCH_PROBE_OK;
    }

    /* Someone already requested this branch: observe only, never clear it. */
    if (c->raw & YUDI_BRANCH_PROBE_ENABLE) {
        c->already_set = 1;
        c->sample_us[0] = 0;
        c->samples[0] = c->raw;
        c->sample_count = 1;
        c->stuck = 1;
        c->clk_off_held = c->clk_off_before;
        c->after_restore = c->raw;
        c->clk_off_restored = c->clk_off_before;
        c->restored = 1;
        return YUDI_BRANCH_PROBE_OK;
    }

    c->probed = 1;
    c->write_value = c->raw | YUDI_BRANCH_PROBE_ENABLE;
    wr(io, off, c->write_value);
    ++c->write_count;

    for (unsigned i = 0; i < YUDI_BRANCH_PROBE_SAMPLE_COUNT; ++i) {
        if (i)
            delay(io, kSampleUs[i] - kSampleUs[i - 1u]);
        c->sample_us[i] = kSampleUs[i];
        c->samples[i] = rd(io, off);
        ++c->sample_count;
    }
    c->stuck = (c->samples[YUDI_BRANCH_PROBE_SAMPLE_COUNT - 1u] &
                YUDI_BRANCH_PROBE_ENABLE) != 0;
    c->clk_off_held =
        (c->samples[YUDI_BRANCH_PROBE_SAMPLE_COUNT - 1u] &
         YUDI_BRANCH_PROBE_CLK_OFF) != 0;

    /* Exact baseline value; the guard above guarantees CLK_DIS is clear. */
    wr(io, off, c->raw);
    ++c->write_count;

    c->after_restore = wait_restore(io, off, c->raw);
    c->clk_off_restored = (c->after_restore & YUDI_BRANCH_PROBE_CLK_OFF) != 0;
    c->restored =
        ((c->after_restore ^ c->raw) & YUDI_BRANCH_PROBE_ENABLE) == 0;
    return c->restored ? YUDI_BRANCH_PROBE_OK : YUDI_BRANCH_PROBE_RESTORE;
}

int yudi_gpu_branch_probe_run(const YudiMmio *gpucc,
                              YudiBranchProbeResult *out)
{
    int result = YUDI_BRANCH_PROBE_OK;
    int rc;

    if (!valid(gpucc) || !out)
        return YUDI_BRANCH_PROBE_INVALID;

    clear_channel(&out->freq, YUDI_BRANCH_PROBE_FREQ_MEASURE);
    clear_channel(&out->memnoc, YUDI_BRANCH_PROBE_MEMNOC_GFX);
    clear_channel(&out->ahb, YUDI_BRANCH_PROBE_AHB);
    out->control_ok = 0;
    out->aborted = 0;

    out->gx_gmu_raw = rd(gpucc, YUDI_BRANCH_PROBE_GX_GMU);
    out->gx_gmu_clk_off =
        (out->gx_gmu_raw & YUDI_BRANCH_PROBE_CLK_OFF) != 0;

    /* Control first: it proves branch CBCR writes and CLK_OFF in this state. */
    rc = probe_channel(gpucc, YUDI_BRANCH_PROBE_FREQ_MEASURE, &out->freq);
    if (rc)
        result = rc;
    out->control_ok = out->freq.probed && out->freq.stuck &&
                      out->freq.clk_off_before && !out->freq.clk_off_held;
    if (!out->freq.probed || !out->freq.stuck) {
        /* No usable control: do not write hardware-managed branches. */
        out->aborted = 1;
        return result;
    }

    rc = probe_channel(gpucc, YUDI_BRANCH_PROBE_MEMNOC_GFX, &out->memnoc);
    if (rc)
        result = rc;
    rc = probe_channel(gpucc, YUDI_BRANCH_PROBE_AHB, &out->ahb);
    if (rc)
        result = rc;
    return result;
}
