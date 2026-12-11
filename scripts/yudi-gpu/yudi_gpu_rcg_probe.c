#include "yudi_gpu_rcg_probe.h"

#include <stddef.h>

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

/* Stage 16C step notifier: a NULL observer turns every call into a no-op. */
typedef struct {
    YudiRcgProbeObserver observer;
    void *ctx;
    YudiRcgProbeResult *out;
} RcgNotify;

static void notify_step(const RcgNotify *notify, unsigned step)
{
    if (notify->observer)
        notify->observer(notify->ctx, step, notify->out);
}

static int poll_update_clear(const YudiMmio *io, uint32_t cmd_off)
{
    for (unsigned i = 0; i < YUDI_RCG_PROBE_POLLS; ++i) {
        if (!(rd(io, cmd_off) & YUDI_RCG_PROBE_CMD_UPDATE))
            return YUDI_RCG_PROBE_OK;
        delay(io, 1);
    }
    return YUDI_RCG_PROBE_UPDATE_TIMEOUT;
}

static int poll_root_on(const YudiMmio *io, uint32_t cmd_off)
{
    for (unsigned i = 0; i < YUDI_RCG_PROBE_POLLS; ++i) {
        if (!(rd(io, cmd_off) & YUDI_RCG_PROBE_CMD_ROOT_OFF))
            return YUDI_RCG_PROBE_OK;
        delay(io, 1);
    }
    return YUDI_RCG_PROBE_ROOT_TIMEOUT;
}

static int pulse_update(const YudiMmio *io, uint32_t cmd_off)
{
    const uint32_t cmd = rd(io, cmd_off);
    wr(io, cmd_off, cmd | YUDI_RCG_PROBE_CMD_UPDATE);
    return poll_update_clear(io, cmd_off);
}

/* clk_rcg2_enable(): force root, configure the row, clear force root. Every
 * completed write group is announced before the next one starts. */
static int program_row(const YudiMmio *io, uint32_t cmd_off, uint32_t cfg_off,
                       uint32_t pre_div, uint32_t src, YudiRcgProbeRow *row,
                       const RcgNotify *notify, unsigned step_root,
                       unsigned step_cfg, unsigned step_done)
{
    row->cmd_before = rd(io, cmd_off);
    row->cfg_before = rd(io, cfg_off);
    row->root_rc = YUDI_RCG_PROBE_OK;
    row->cfg_rc = YUDI_RCG_PROBE_OK;
    row->cfg_programmed = 0;
    row->cmd_after_program = 0;
    row->cfg_after_program = 0;

    wr(io, cmd_off, row->cmd_before | YUDI_RCG_PROBE_CMD_ROOT_EN);
    row->root_rc = poll_root_on(io, cmd_off);
    notify_step(notify, step_root);
    if (row->root_rc)
        return row->root_rc;

    row->cfg_programmed = (rd(io, cfg_off) & ~YUDI_RCG_PROBE_CFG_WRITE_MASK) |
                          pre_div |
                          (src << YUDI_RCG_PROBE_CFG_SRC_SEL_SHIFT) |
                          YUDI_RCG_PROBE_CFG_HW_CLK_CTRL;
    wr(io, cfg_off, row->cfg_programmed);
    /* Force the posted write to complete before the step is announced. */
    row->cfg_after_program = rd(io, cfg_off);
    notify_step(notify, step_cfg);
    row->cfg_rc = pulse_update(io, cmd_off);
    row->cmd_after_program = rd(io, cmd_off);
    row->cfg_after_program = rd(io, cfg_off);
    if (row->cfg_rc) {
        notify_step(notify, step_done);
        return row->cfg_rc;
    }

    wr(io, cmd_off,
       rd(io, cmd_off) & ~YUDI_RCG_PROBE_CMD_ROOT_EN);
    (void)rd(io, cmd_off);
    notify_step(notify, step_done);
    return YUDI_RCG_PROBE_OK;
}

/* Restore both rows exactly, clearing ROOT_EN first so the configured value is
 * what gets written back. */
static int restore_rows(const YudiMmio *io, const YudiRcgProbeResult *saved,
                        YudiRcgProbeResult *out)
{
    wr(io, YUDI_RCG_PROBE_GMU_CMD,
       rd(io, YUDI_RCG_PROBE_GMU_CMD) & ~YUDI_RCG_PROBE_CMD_ROOT_EN);
    wr(io, YUDI_RCG_PROBE_GMU_CFG, saved->gmu.cfg_before);
    (void)pulse_update(io, YUDI_RCG_PROBE_GMU_CMD);
    wr(io, YUDI_RCG_PROBE_GMU_CMD, saved->gmu.cmd_before);

    wr(io, YUDI_RCG_PROBE_XO_CMD,
       rd(io, YUDI_RCG_PROBE_XO_CMD) & ~YUDI_RCG_PROBE_CMD_ROOT_EN);
    wr(io, YUDI_RCG_PROBE_XO_CFG, saved->xo.cfg_before);
    (void)pulse_update(io, YUDI_RCG_PROBE_XO_CMD);
    wr(io, YUDI_RCG_PROBE_XO_CMD, saved->xo.cmd_before);

    out->gmu_cmd_restored = rd(io, YUDI_RCG_PROBE_GMU_CMD);
    out->gmu_cfg_restored = rd(io, YUDI_RCG_PROBE_GMU_CFG);
    out->xo_cmd_restored = rd(io, YUDI_RCG_PROBE_XO_CMD);
    out->xo_cfg_restored = rd(io, YUDI_RCG_PROBE_XO_CFG);
    out->restored = out->gmu_cmd_restored == saved->gmu.cmd_before &&
                    out->gmu_cfg_restored == saved->gmu.cfg_before &&
                    out->xo_cmd_restored == saved->xo.cmd_before &&
                    out->xo_cfg_restored == saved->xo.cfg_before;
    return out->restored ? YUDI_RCG_PROBE_OK : YUDI_RCG_PROBE_RESTORE;
}

int yudi_gpu_rcg_probe_run_observed(const YudiMmio *gpucc,
                                    YudiRcgProbeMeasure measure,
                                    void *measure_ctx,
                                    YudiRcgProbeObserver observer,
                                    void *observer_ctx,
                                    YudiRcgProbeResult *out)
{
    YudiRcgProbeResult saved;
    RcgNotify notify;
    int result = YUDI_RCG_PROBE_OK;
    int rc;

    if (!valid(gpucc) || !measure || !out)
        return YUDI_RCG_PROBE_INVALID;

    __builtin_memset(out, 0, sizeof(*out));
    notify.observer = observer;
    notify.ctx = observer_ctx;
    notify.out = out;
    notify_step(&notify, YUDI_RCG_PROBE_STEP_ENTER);

    out->gmu.cmd_before = rd(gpucc, YUDI_RCG_PROBE_GMU_CMD);
    out->gmu.cfg_before = rd(gpucc, YUDI_RCG_PROBE_GMU_CFG);
    out->xo.cmd_before = rd(gpucc, YUDI_RCG_PROBE_XO_CMD);
    out->xo.cfg_before = rd(gpucc, YUDI_RCG_PROBE_XO_CFG);

    /* The taps are evidence, not a gate: failures are recorded, not fatal. */
    if (measure(measure_ctx, YUDI_RCG_PROBE_SRC_CXO, &out->cxo_before_hz))
        out->rate_before_rc = -1;
    if (measure(measure_ctx, YUDI_RCG_PROBE_SRC_CX_GMU, &out->cx_gmu_before_hz))
        out->rate_before_rc = -1;
    if (measure(measure_ctx, YUDI_RCG_PROBE_SRC_GX_GMU, &out->gx_gmu_before_hz))
        out->rate_before_rc = -1;
    notify_step(&notify, YUDI_RCG_PROBE_STEP_BASELINE);

    saved = *out;

    rc = program_row(gpucc, YUDI_RCG_PROBE_GMU_CMD, YUDI_RCG_PROBE_GMU_CFG,
                     YUDI_RCG_PROBE_GMU_PRE_DIV, YUDI_RCG_PROBE_GMU_SRC,
                     &out->gmu, &notify, YUDI_RCG_PROBE_STEP_GMU_ROOT,
                     YUDI_RCG_PROBE_STEP_GMU_CFG,
                     YUDI_RCG_PROBE_STEP_GMU_PROGRAMMED);
    if (rc) {
        result = rc;
        goto restore;
    }
    if (measure(measure_ctx, YUDI_RCG_PROBE_SRC_CX_GMU,
                &out->cx_gmu_after_hz))
        out->rate_gmu_rc = -1;
    notify_step(&notify, YUDI_RCG_PROBE_STEP_GMU_MEASURED);

    rc = program_row(gpucc, YUDI_RCG_PROBE_XO_CMD, YUDI_RCG_PROBE_XO_CFG,
                     YUDI_RCG_PROBE_XO_PRE_DIV, YUDI_RCG_PROBE_XO_SRC,
                     &out->xo, &notify, YUDI_RCG_PROBE_STEP_XO_ROOT,
                     YUDI_RCG_PROBE_STEP_XO_CFG,
                     YUDI_RCG_PROBE_STEP_XO_PROGRAMMED);
    if (rc) {
        result = rc;
        goto restore;
    }
    if (measure(measure_ctx, YUDI_RCG_PROBE_SRC_CXO, &out->cxo_after_hz))
        out->rate_xo_rc = -1;
    notify_step(&notify, YUDI_RCG_PROBE_STEP_XO_MEASURED);

restore:
    notify_step(&notify, YUDI_RCG_PROBE_STEP_BEFORE_RESTORE);
    {
        const int restore_rc = restore_rows(gpucc, &saved, out);
        if (restore_rc)
            result = restore_rc;
    }
    notify_step(&notify, YUDI_RCG_PROBE_STEP_RESTORED);
    return result;
}

int yudi_gpu_rcg_probe_run(const YudiMmio *gpucc, YudiRcgProbeMeasure measure,
                           void *measure_ctx, YudiRcgProbeResult *out)
{
    return yudi_gpu_rcg_probe_run_observed(gpucc, measure, measure_ctx, NULL,
                                           NULL, out);
}
