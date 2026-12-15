#include "yudi_cx_power.h"
#include <stddef.h>

#define RSC_CMD_POLLS 5000u
#define RSC_CMD_DELAY_US 100u

static uint32_t rd(const YudiMmio *io, uint32_t offset)
{
    return io->read(io->ctx, offset);
}

static void wr(const YudiMmio *io, uint32_t offset, uint32_t value)
{
    io->write(io->ctx, offset, value);
}

int yudi_clock_stage_classify(unsigned stage)
{
    if (!stage || stage == 27 || (stage > 30 && stage != 40))
        return YUDI_CLOCK_STAGE_INVALID;
    switch (stage) {
    case 18: case 20: case 25: case 26:
    case 28: case 29: case 30: case 40:
        return (int)stage;
    default:
        return YUDI_CLOCK_STAGE_COMMON_VOTE;
    }
}

uint32_t yudi_rsc_tcs_reg(unsigned tcs, uint32_t reg)
{
    return YUDI_RSC_TCS_OFFSET + tcs * YUDI_RSC_TCS_STRIDE + reg;
}

uint32_t yudi_rsc_cmd_reg(unsigned tcs, unsigned command, uint32_t reg)
{
    return yudi_rsc_tcs_reg(tcs, reg) + command * YUDI_RSC_CMD_STRIDE;
}

int yudi_rsc_find_active_tcs_filtered(const YudiMmio *rsc, unsigned *tcs,
                                      YudiRscTcsAvailableFn available,
                                      void *available_ctx)
{
    unsigned i;
    if (!rsc || !tcs || !rsc->read) return -1;
    for (i = 0; i < YUDI_RSC_ACTIVE_TCS_COUNT; ++i) {
        if (available && !available(available_ctx, i)) continue;
        const uint32_t control = rd(rsc, yudi_rsc_tcs_reg(i, YUDI_RSC_CONTROL));
        const uint32_t enabled = rd(rsc, yudi_rsc_tcs_reg(i, YUDI_RSC_CMD_ENABLE));
        if (!(control & (YUDI_RSC_TCS_TRIGGER | YUDI_RSC_TCS_AMC_ENABLE)) &&
            !enabled) {
            *tcs = i;
            return 0;
        }
    }
    return -2;
}

int yudi_rsc_find_active_tcs(const YudiMmio *rsc, unsigned *tcs)
{
    return yudi_rsc_find_active_tcs_filtered(rsc, tcs, NULL, NULL);
}

int yudi_rsc_send_single(const YudiMmio *rsc, unsigned tcs,
                         uint32_t address, uint32_t data)
{
    unsigned i;
    uint32_t control;
    if (!rsc || !rsc->read || !rsc->write || !rsc->udelay || tcs >= YUDI_RSC_ACTIVE_TCS_COUNT)
        return -1;
    if (!address) return -3;
    control = rd(rsc, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL));
    if ((control & (YUDI_RSC_TCS_TRIGGER | YUDI_RSC_TCS_AMC_ENABLE)) ||
        rd(rsc, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CMD_ENABLE)))
        return -2;

    wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_WAIT_COMPLETE), 1);
    wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_MSGID), YUDI_RSC_MSGID_WRITE_WAIT);
    wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_ADDR), address);
    wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_DATA), data);
    wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_ENABLE), 1);
    wr(rsc, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL),
       YUDI_RSC_TCS_AMC_ENABLE);
    /* Same order as rpmh-rsc.c: enable AMC first, then set trigger while
     * preserving AMC_ENABLE. Writing only trigger clears the enable bit and
     * leaves the command unissued (observed in 34FEDF16). */
    wr(rsc, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL),
       YUDI_RSC_TCS_AMC_ENABLE | YUDI_RSC_TCS_TRIGGER);

    for (i = 0; i < RSC_CMD_POLLS; ++i) {
        const uint32_t status = rd(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_STATUS));
        if (status & YUDI_RSC_CMD_STATUS_COMPLETE) {
            wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_ENABLE), 0);
            wr(rsc, yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_WAIT_COMPLETE), 0);
            wr(rsc, YUDI_RSC_TCS_OFFSET + YUDI_RSC_IRQ_CLEAR, 1u << tcs);
            wr(rsc, yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL), 0);
            return 0;
        }
        rsc->udelay(rsc->ctx, RSC_CMD_DELAY_US);
    }
    return -5;
}

int yudi_cx_gdsc_enable(const YudiMmio *gpucc, uint32_t *original)
{
    uint32_t value;
    unsigned i;
    if (!gpucc || !original || !gpucc->read || !gpucc->write || !gpucc->udelay)
        return -1;
    value = rd(gpucc, YUDI_CX_GDSCR_OFFSET);
    if (value & YUDI_CX_HW_CONTROL) return -2;
    if (rd(gpucc, YUDI_CX_HW_CTRL_OFFSET) & YUDI_CX_PWR_ON) return -3;
    if (!(value & YUDI_CX_SW_COLLAPSE)) return -4;
    *original = value;

    wr(gpucc, YUDI_CX_GDSCR_OFFSET, value & ~YUDI_CX_SW_COLLAPSE);
    gpucc->udelay(gpucc->ctx, 1);
    /* gdsc-regulator.c polls once, then because hw_ctrl exists polls a
     * second time before reporting failure. Match both bounded passes. */
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (i = 0; i < YUDI_CX_GDS_TIMEOUT_US; ++i) {
            if (rd(gpucc, YUDI_CX_HW_CTRL_OFFSET) & YUDI_CX_PWR_ON)
                return 0;
            gpucc->udelay(gpucc->ctx, 1);
        }
    }
    gpucc->udelay(gpucc->ctx, YUDI_CX_GDS_TIMEOUT_US);
    (void)yudi_cx_gdsc_collapse(gpucc, value);
    return -5;
}

int yudi_cx_gdsc_collapse(const YudiMmio *gpucc, uint32_t original)
{
    uint32_t current;
    (void)original; /* log snapshot only; never overwrite hardware-updated bits */
    if (!gpucc || !gpucc->read || !gpucc->write) return -1;
    current = rd(gpucc, YUDI_CX_GDSCR_OFFSET);
    wr(gpucc, YUDI_CX_GDSCR_OFFSET, current | YUDI_CX_SW_COLLAPSE);
    return 0;
}

int yudi_cx_gdsc_clk_dis_wait(const YudiMmio *gpucc, unsigned *value)
{
    if (!gpucc || !gpucc->read || !value) return -1;
    *value = (rd(gpucc, YUDI_CX_GDSCR_OFFSET) & YUDI_CX_CLK_DIS_WAIT_MASK) >>
             YUDI_CX_CLK_DIS_WAIT_SHIFT;
    return 0;
}

int yudi_cx_gdsc_set_clk_dis_wait(const YudiMmio *gpucc, unsigned value,
                                  YudiCxClkDisWait *state)
{
    uint32_t current, updated;
    if (!gpucc || !gpucc->read || !gpucc->write || !state ||
        value > YUDI_CX_CLK_DIS_WAIT_MAX || state->armed)
        return -1;
    current = rd(gpucc, YUDI_CX_GDSCR_OFFSET);
    state->original = current;
    state->armed = 1;
    updated = (current & ~YUDI_CX_CLK_DIS_WAIT_MASK) |
              ((uint32_t)value << YUDI_CX_CLK_DIS_WAIT_SHIFT);
    if (updated == current) return 0;
    wr(gpucc, YUDI_CX_GDSCR_OFFSET, updated);
    return 1;
}

int yudi_cx_gdsc_restore_clk_dis_wait(const YudiMmio *gpucc,
                                      YudiCxClkDisWait *state)
{
    uint32_t current, updated;
    if (!state) return -1;
    if (!state->armed) return 0;
    if (!gpucc || !gpucc->read || !gpucc->write) return -1;
    current = rd(gpucc, YUDI_CX_GDSCR_OFFSET);
    updated = (current & ~YUDI_CX_CLK_DIS_WAIT_MASK) |
              (state->original & YUDI_CX_CLK_DIS_WAIT_MASK);
    if (updated != current)
        wr(gpucc, YUDI_CX_GDSCR_OFFSET, updated);
    state->armed = 0;
    return updated == current ? 0 : 1;
}
