#include "yudi_gpu_a1.h"

#define GCC_AXI_REQUIRED 1u
#define GCC_MEMNOC_REQUIRED 1u
#define GCC_SNOC_REQUIRED 1u
#define GCC_CFG_AHB_REQUIRED 1u
#define GCC_GPLL0_USER_CTL_MASK \
    (YUDI_A1_GPLL0_FSM_VOTE_RUN | YUDI_A1_GPLL0_POSTDIV_MASK)
#define BRANCH_CLK_OFF (1u << 31)
#define BRANCH_NOC_FSM_ON (0x2u << 28)
#define BRANCH_NOC_MASK (0x7u << 28)

static bool branch_ready(uint32_t value)
{
    return !(value & BRANCH_CLK_OFF) ||
           (value & BRANCH_NOC_MASK) == BRANCH_NOC_FSM_ON;
}

static uint32_t rd(const YudiMmio *io, uint32_t off)
{
    return io->read(io->ctx, off);
}

static void wr(const YudiMmio *io, uint32_t off, uint32_t value)
{
    io->write(io->ctx, off, value);
}

static int valid_io(const YudiMmio *io)
{
    return io && io->read && io->write && io->udelay;
}

static int prerequisites(const YudiMmio *gcc, const YudiMmio *gpucc,
                         YudiGpuA1Result *r)
{
    uint32_t mode, l_val, alpha, user_ctl, vote, axi, memnoc, snoc, cfg_ahb;

    mode = rd(gcc, YUDI_A1_GCC_GPLL0_MODE);
    l_val = rd(gcc, YUDI_A1_GCC_GPLL0_L_VAL);
    alpha = rd(gcc, YUDI_A1_GCC_GPLL0_ALPHA);
    user_ctl = rd(gcc, YUDI_A1_GCC_GPLL0_USER_CTL);
    vote = rd(gcc, YUDI_A1_GCC_GPLL0_VOTE);
    axi = rd(gcc, YUDI_A1_GCC_DDRSS_GPU_AXI);
    memnoc = rd(gcc, YUDI_A1_GCC_GPU_MEMNOC);
    snoc = rd(gcc, YUDI_A1_GCC_GPU_SNOC_DVM);
    cfg_ahb = rd(gcc, YUDI_A1_GCC_GPU_CFG_AHB);

    /* Exact measured parent: L low16=31, ALPHA=0x4000, FSM vote-run and
     * post-div raw=1 (/2). Do not generalize this first write candidate. */
    if (!(mode & YUDI_A1_GPLL0_LOCK) ||
        (l_val & 0xffffu) != 31u || (alpha & 0xffffu) != 0x4000u ||
        (user_ctl & GCC_GPLL0_USER_CTL_MASK) !=
            (YUDI_A1_GPLL0_FSM_VOTE_RUN | YUDI_A1_GPLL0_POSTDIV_DIV2) ||
        !(vote & YUDI_A1_GPLL0_VOTE_BIT) ||
        !(axi & GCC_AXI_REQUIRED) || !(memnoc & GCC_MEMNOC_REQUIRED) ||
        !(snoc & GCC_SNOC_REQUIRED) || !(cfg_ahb & GCC_CFG_AHB_REQUIRED) ||
        !branch_ready(memnoc) || !branch_ready(cfg_ahb))
        return -5;

    r->gcc_before = rd(gcc, YUDI_A1_GCC_GPU_GPLL0_BRANCH);
    r->gmu_cmd_before = rd(gpucc, YUDI_A1_GPUCC_GMU_RCG);
    r->gmu_cfg_before = rd(gpucc, YUDI_A1_GPUCC_GMU_RCG + 4);
    r->hub_cmd_before = rd(gpucc, YUDI_A1_GPUCC_HUB_RCG);
    r->hub_cfg_before = rd(gpucc, YUDI_A1_GPUCC_HUB_RCG + 4);
    r->ahb_before = rd(gpucc, YUDI_A1_GPUCC_AHB);

    /* Require the observed unconfigured roots and already-enabled downstream
     * branches. This prevents adopting an unknown owner mid-sequence. */
    if ((r->gmu_cmd_before & (YUDI_RCG_CMD_UPDATE | YUDI_RCG_CMD_ROOT_EN)) ||
        (r->hub_cmd_before & (YUDI_RCG_CMD_UPDATE | YUDI_RCG_CMD_ROOT_EN)) ||
        (r->gmu_cfg_before != 0 || r->hub_cfg_before != 0))
        return -5;
    if (!(rd(gpucc, YUDI_A1_GPUCC_CX_GMU) & YUDI_A1_BRANCH_ENABLE) ||
        !(rd(gpucc, YUDI_A1_GPUCC_CXO) & YUDI_A1_BRANCH_ENABLE) ||
        !(rd(gpucc, YUDI_A1_GPUCC_HUB_CX) & YUDI_A1_BRANCH_ENABLE) ||
        !(rd(gpucc, YUDI_A1_GPUCC_HUB_AON) & YUDI_A1_BRANCH_ENABLE) ||
        !branch_ready(rd(gpucc, YUDI_A1_GPUCC_CX_GMU)) ||
        !branch_ready(rd(gpucc, YUDI_A1_GPUCC_CXO)) ||
        !branch_ready(rd(gpucc, YUDI_A1_GPUCC_HUB_CX)) ||
        !branch_ready(rd(gpucc, YUDI_A1_GPUCC_HUB_AON)))
        return -5;
    r->hub_cx_div = rd(gpucc, YUDI_A1_GPUCC_HUB_CX_DIV);
    r->hub_ahb_div = rd(gpucc, YUDI_A1_GPUCC_HUB_AHB_DIV);
    /* clk_regmap_div_ro_ops has no table and no RAW flag: divisor=raw+1.
     * Approve only the measured /1 configuration for this first candidate. */
    if (r->hub_cx_div != 0 || r->hub_ahb_div != 0)
        return -5;
    return 0;
}

static int configure_root(const YudiMmio *gpucc, uint32_t cmd,
                          uint32_t raw, uint32_t src_sel,
                          unsigned *cfg_written)
{
    YudiGpuRcg rcg = {cmd, 5};
    int rc = yudi_gpu_rcg_force_root(gpucc, rcg, true);
    if (rc)
        return rc;
    rc = yudi_gpu_rcg_wait_root_on(gpucc, rcg);
    if (rc) {
        int clear = yudi_gpu_rcg_force_root(gpucc, rcg, false);
        return clear ? clear : rc;
    }
    *cfg_written = 1; /* configure() writes CFG before polling UPDATE. */
    rc = yudi_gpu_rcg_configure(gpucc, rcg, raw, src_sel, 1);
    if (rc) {
        int clear = yudi_gpu_rcg_force_root(gpucc, rcg, false);
        return clear ? clear : rc;
    }
    return 0;
}

static int restore_root(const YudiMmio *gpucc, uint32_t cmd,
                        uint32_t cfg_before, uint32_t cmd_before)
{
    YudiGpuRcg rcg = {cmd, 5};
    uint32_t current_cmd;
    int result = 0, rc;

    /* Force the root on and issue an UPDATE for the original CFG. Writing
     * CFG alone does not switch the mux. For this candidate the accepted
     * original update fields are zero, but preserve all other CFG bits. */
    rc = yudi_gpu_rcg_force_root(gpucc, rcg, true);
    if (rc && !result)
        result = rc;
    rc = yudi_gpu_rcg_wait_root_on(gpucc, rcg);
    if (rc) {
        if (!result)
            result = rc;
        return result;
    }
    wr(gpucc, cmd + 4, cfg_before);
    current_cmd = rd(gpucc, cmd);
    wr(gpucc, cmd, current_cmd | YUDI_RCG_CMD_UPDATE);
    rc = yudi_gpu_rcg_wait_update_clear(gpucc, rcg);
    if (rc) {
        /* The requested/original mux may not have taken effect. Keep ROOT_EN
         * and the shared parent requests; stage4 must also keep CX powered. */
        if (!result)
            result = rc;
        return result;
    }
    rc = yudi_gpu_rcg_force_root(gpucc, rcg, false);
    if (rc && !result)
        result = rc;
    if (!(cmd_before & YUDI_RCG_CMD_ROOT_EN)) {
        current_cmd = rd(gpucc, cmd);
        wr(gpucc, cmd, current_cmd & ~YUDI_RCG_CMD_ROOT_EN);
    }
    return result;
}

int yudi_gpu_a1_run(const YudiMmio *gpucc, const YudiMmio *gcc,
                    YudiA1ObserveFn observe, void *observe_ctx,
                    YudiGpuA1Result *result)
{
    YudiGpuA1Result local;
    int rc, rollback = 0;

    if (!valid_io(gpucc) || !valid_io(gcc) || !result)
        return -1;
    /* No libc in the freestanding kernel probe: zero every field manually. */
    local.phase = YUDI_A1_PHASE_PREREQUISITE;
    local.error_phase = 0;
    local.rollback_rc = 0;
    local.gcc_created = 0;
    local.ahb_created = 0;
    local.gmu_attempted = 0;
    local.hub_attempted = 0;
    local.gmu_cfg_written = 0;
    local.hub_cfg_written = 0;
    local.gmu_programmed = 0;
    local.hub_programmed = 0;
    local.ahb_readback = 0;
    local.ahb_held = 0;
    local.retained = 0;
    local.fatal = 0;
    local.keep_cx = 0;
    local.gcc_before = 0;
    local.gmu_cmd_before = 0;
    local.gmu_cfg_before = 0;
    local.hub_cmd_before = 0;
    local.hub_cfg_before = 0;
    local.ahb_before = 0;
    local.hub_cx_div = 0;
    local.hub_ahb_div = 0;
    *result = local;

    rc = prerequisites(gcc, gpucc, &local);
    if (rc) {
        local.error_phase = local.phase;
        goto out;
    }
    if (observe)
        observe(observe_ctx, YUDI_A1_OBS_BEFORE);

    local.phase = YUDI_A1_PHASE_GCC;
    if (!(local.gcc_before & YUDI_A1_GCC_GPU_GPLL0_DIV_BIT)) {
        wr(gcc, YUDI_A1_GCC_GPU_GPLL0_BRANCH,
           local.gcc_before | YUDI_A1_GCC_GPU_GPLL0_DIV_BIT);
        local.gcc_created = 1;
        gcc->udelay(gcc->ctx, YUDI_A1_BRANCH_DELAY_US);
    }
    if (observe)
        observe(observe_ctx, YUDI_A1_OBS_GCC_REQUEST);

    local.phase = YUDI_A1_PHASE_GMU;
    local.gmu_attempted = 1;
    rc = configure_root(gpucc, YUDI_A1_GPUCC_GMU_RCG, 2, 6,
                        &local.gmu_cfg_written);
    if (rc)
        goto rollback;
    local.gmu_programmed = 1;
    if (observe)
        observe(observe_ctx, YUDI_A1_OBS_GMU_CONFIGURED);

    local.phase = YUDI_A1_PHASE_HUB;
    local.hub_attempted = 1;
    rc = configure_root(gpucc, YUDI_A1_GPUCC_HUB_RCG, 3, 6,
                        &local.hub_cfg_written);
    if (rc)
        goto rollback;
    local.hub_programmed = 1;
    if (observe)
        observe(observe_ctx, YUDI_A1_OBS_HUB_CONFIGURED);

    /* HUB AHB divider 0 means bypass /4? Do not assume: this experiment only
     * tests whether AHB request now persists; no divider write is allowed. */
    local.phase = YUDI_A1_PHASE_AHB;
    if (!(local.ahb_before & YUDI_A1_BRANCH_ENABLE)) {
        wr(gpucc, YUDI_A1_GPUCC_AHB,
           local.ahb_before | YUDI_A1_BRANCH_ENABLE);
        local.ahb_created = 1;
    }
    gpucc->udelay(gpucc->ctx, YUDI_A1_BRANCH_DELAY_US);
    local.ahb_readback = rd(gpucc, YUDI_A1_GPUCC_AHB);
    local.ahb_held = (local.ahb_readback & YUDI_A1_BRANCH_ENABLE) != 0;
    if (observe)
        observe(observe_ctx, YUDI_A1_OBS_AHB_SAMPLED);
    if (local.ahb_created && !local.ahb_held) {
        rc = -5;
        goto rollback;
    }

    /* Success is a sampled request, not a claim of clock readiness. */
    rc = 0;

rollback:
    if (rc)
        local.error_phase = local.phase;
    local.phase = YUDI_A1_PHASE_ROLLBACK;
    if (local.hub_cfg_written) {
        int one = restore_root(gpucc, YUDI_A1_GPUCC_HUB_RCG,
                               local.hub_cfg_before, local.hub_cmd_before);
        if (one && !rollback)
            rollback = one;
        if (one) {
            local.fatal = 1;
            local.keep_cx = 1;
        }
        local.hub_programmed = 0;
    }
    if (local.gmu_cfg_written) {
        int one = restore_root(gpucc, YUDI_A1_GPUCC_GMU_RCG,
                               local.gmu_cfg_before, local.gmu_cmd_before);
        if (one && !rollback)
            rollback = one;
        if (one) {
            local.fatal = 1;
            local.keep_cx = 1;
        }
        local.gmu_programmed = 0;
    }
    /* Shared request bits are reference-counted by other potential owners.
     * This probe has no global clock lock, so once set it never clears them
     * during the same boot, even on failure. */
    if (local.ahb_created)
        local.retained |= 1u;
    if (local.gcc_created)
        local.retained |= 2u;
    if (observe)
        observe(observe_ctx, YUDI_A1_OBS_ROLLBACK_DONE);

out:
    local.rollback_rc = rollback;
    *result = local;
    return rc ? rc : rollback;
}
