#include "yudi_gpu_rcg.h"

static uint32_t rd(const YudiMmio *io, uint32_t off)
{
    return io->read(io->ctx, off);
}

static void wr(const YudiMmio *io, uint32_t off, uint32_t value)
{
    io->write(io->ctx, off, value);
}

static int validate_rcg(const YudiMmio *gpucc, YudiGpuRcg rcg)
{
    if (!gpucc || !gpucc->read || !gpucc->write)
        return -1;
    if (!rcg.cmd || (rcg.cmd & 3) || rcg.hid_width == 0 ||
        rcg.hid_width > 5)
        return -22;
    return 0;
}

static int validate_configure(const YudiMmio *gpucc, YudiGpuRcg rcg,
                              uint32_t pre_div_raw, uint32_t src_sel,
                              unsigned hw_clk_ctrl)
{
    int result = validate_rcg(gpucc, rcg);
    if (result)
        return result;
    if (!gpucc->udelay)
        return -1;
    if (pre_div_raw >= (1u << rcg.hid_width) || src_sel > 7 ||
        hw_clk_ctrl > 1)
        return -22;
    return 0;
}

int yudi_gpu_rcg_configure(const YudiMmio *gpucc, YudiGpuRcg rcg,
                           uint32_t pre_div_raw, uint32_t src_sel,
                           unsigned hw_clk_ctrl)
{
    const uint32_t cfg_offset = rcg.cmd + 4;
    uint32_t cmd, cfg, mask, requested;
    unsigned i;
    int result = validate_configure(gpucc, rcg, pre_div_raw, src_sel,
                                     hw_clk_ctrl);
    if (result)
        return result;

    mask = ((1u << rcg.hid_width) - 1) |
           YUDI_RCG_CFG_SRC_SEL_MASK | YUDI_RCG_CFG_MODE_MASK |
           YUDI_RCG_CFG_HW_CLK_CTRL;
    requested = (pre_div_raw & ((1u << rcg.hid_width) - 1)) |
                (src_sel << YUDI_RCG_CFG_SRC_SEL_SHIFT) |
                (hw_clk_ctrl ? YUDI_RCG_CFG_HW_CLK_CTRL : 0);
    cfg = rd(gpucc, cfg_offset);
    wr(gpucc, cfg_offset, (cfg & ~mask) | (requested & mask));

    /* update_config() uses RMW so ROOT_EN is not cleared by the UPDATE. */
    cmd = rd(gpucc, rcg.cmd);
    wr(gpucc, rcg.cmd, cmd | YUDI_RCG_CMD_UPDATE);
    for (i = 0; i < YUDI_RCG_UPDATE_POLLS; ++i) {
        cmd = rd(gpucc, rcg.cmd);
        if (!(cmd & YUDI_RCG_CMD_UPDATE))
            break;
        gpucc->udelay(gpucc->ctx, 1);
    }
    if (i == YUDI_RCG_UPDATE_POLLS)
        result = -16;
    return result;
}

int yudi_gpu_rcg_force_root(const YudiMmio *gpucc, YudiGpuRcg rcg,
                            bool force)
{
    uint32_t cmd;
    int result = validate_rcg(gpucc, rcg);
    if (result)
        return result;
    cmd = rd(gpucc, rcg.cmd);
    wr(gpucc, rcg.cmd, force ? (cmd | YUDI_RCG_CMD_ROOT_EN)
                             : (cmd & ~YUDI_RCG_CMD_ROOT_EN));
    return 0;
}

int yudi_gpu_rcg_wait_update_clear(const YudiMmio *gpucc, YudiGpuRcg rcg)
{
    unsigned i;
    int result = validate_rcg(gpucc, rcg);
    if (result)
        return result;
    if (!gpucc->udelay)
        return -1;
    for (i = 0; i < YUDI_RCG_UPDATE_POLLS; ++i) {
        if (!(rd(gpucc, rcg.cmd) & YUDI_RCG_CMD_UPDATE))
            return 0;
        gpucc->udelay(gpucc->ctx, 1);
    }
    return -16;
}

int yudi_gpu_rcg_wait_root_on(const YudiMmio *gpucc, YudiGpuRcg rcg)
{
    unsigned i;
    int result = validate_rcg(gpucc, rcg);
    if (result)
        return result;
    if (!gpucc->udelay)
        return -1;
    for (i = 0; i < YUDI_RCG_UPDATE_POLLS; ++i) {
        if (!(rd(gpucc, rcg.cmd) & YUDI_RCG_CMD_ROOT_OFF))
            return 0;
        gpucc->udelay(gpucc->ctx, 1);
    }
    return -16;
}

static int safe_configure(const YudiMmio *gpucc, YudiGpuRcg rcg,
                          uint32_t pre_div_raw, uint32_t src_sel)
{
    int result = validate_configure(gpucc, rcg, pre_div_raw, src_sel, 1);
    int configure_result, clear_result;

    /* Reject bad values before asserting ROOT_EN. */
    if (result)
        return result;
    result = yudi_gpu_rcg_force_root(gpucc, rcg, true);
    if (result)
        return result;

    configure_result = yudi_gpu_rcg_configure(gpucc, rcg, pre_div_raw,
                                              src_sel, 1);
    /* clk_rcg2_enable/disable clear force even when update_config timed out. */
    clear_result = yudi_gpu_rcg_force_root(gpucc, rcg, false);
    return configure_result ? configure_result : clear_result;
}

int yudi_gpu_rcg_safe_enable(const YudiMmio *gpucc, YudiGpuRcg rcg,
                             uint32_t pre_div_raw, uint32_t src_sel)
{
    return safe_configure(gpucc, rcg, pre_div_raw, src_sel);
}

int yudi_gpu_rcg_safe_disable(const YudiMmio *gpucc, YudiGpuRcg rcg)
{
    /* HUB has no CXO entry in its frequency table; safe-off still uses the
     * standalone CXO row with pre_div=1/raw=1 and source 0. */
    return safe_configure(gpucc, rcg, 1, 0);
}
