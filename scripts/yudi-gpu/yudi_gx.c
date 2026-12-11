#include "yudi_gx.h"

#include <stddef.h>

#define GDSC_PWR_ON (1u << 31)
#define GDSC_RETAIN_FF (1u << 11)
#define GDSC_HW_CONTROL (1u << 1)
#define GDSC_SW_COLLAPSE (1u << 0)
#define DOMAIN_CLAMP_IO (1u << 0)
#define DOMAIN_GMEM_RESET (1u << 4)

static int valid_io(const YudiMmio *io)
{
    return io && io->read && io->write && io->udelay;
}

static int poll_power(const YudiMmio *io, int want_on, unsigned *timed_out)
{
    for (unsigned i = 0; i < YUDI_GX_POLL_LIMIT; ++i) {
        uint32_t value = io->read(io->ctx, YUDI_GX_GDSCR_OFFSET);
        int on = (value & GDSC_PWR_ON) != 0;
        if (on == want_on) return 0;
        io->udelay(io->ctx, YUDI_GX_TIMEOUT_US);
    }
    *timed_out = 1;
    return -1;
}

int yudi_gx_enable(const YudiMmio *gpucc, YudiGxState *out)
{
    static const uint32_t bcr[] = {
        YUDI_GX_BCR_GX, YUDI_GX_BCR_ACD, YUDI_GX_BCR_GMEM
    };
    uint32_t value;

    if (!valid_io(gpucc) || !out) return YUDI_GX_INVALID;
    out->gdscr_original = gpucc->read(gpucc->ctx, YUDI_GX_GDSCR_OFFSET);
    out->domain_original = gpucc->read(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET);
    out->hw_control = 0;
    out->timed_out = 0;
    out->enabled = 0;
    if (out->gdscr_original & GDSC_HW_CONTROL) {
        out->hw_control = 1;
        return YUDI_GX_BUSY;
    }

    for (unsigned i = 0; i < sizeof(bcr) / sizeof(bcr[0]); ++i)
        gpucc->write(gpucc->ctx, bcr[i],
                     gpucc->read(gpucc->ctx, bcr[i]) | 1u);
    gpucc->udelay(gpucc->ctx, 1);
    for (unsigned i = 0; i < sizeof(bcr) / sizeof(bcr[0]); ++i)
        gpucc->write(gpucc->ctx, bcr[i],
                     gpucc->read(gpucc->ctx, bcr[i]) & ~1u);

    value = gpucc->read(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET);
    gpucc->write(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET, value | DOMAIN_GMEM_RESET);
    gpucc->udelay(gpucc->ctx, 1);
    value = gpucc->read(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET);
    gpucc->write(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET,
                 value & ~DOMAIN_GMEM_RESET);
    value = gpucc->read(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET);
    gpucc->write(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET, value & ~DOMAIN_CLAMP_IO);

    value = gpucc->read(gpucc->ctx, YUDI_GX_GDSCR_OFFSET);
    gpucc->write(gpucc->ctx, YUDI_GX_GDSCR_OFFSET, value & ~GDSC_SW_COLLAPSE);
    gpucc->udelay(gpucc->ctx, 1);
    if (poll_power(gpucc, 1, &out->timed_out)) return YUDI_GX_TIMEOUT;

    value = gpucc->read(gpucc->ctx, YUDI_GX_GDSCR_OFFSET);
    if (!(value & GDSC_RETAIN_FF))
        gpucc->write(gpucc->ctx, YUDI_GX_GDSCR_OFFSET, value | GDSC_RETAIN_FF);
    out->enabled = 1;
    return YUDI_GX_OK;
}

int yudi_gx_disable(const YudiMmio *gpucc, YudiGxState *out)
{
    uint32_t value;
    int timeout;

    if (!valid_io(gpucc) || !out || !out->enabled) return YUDI_GX_INVALID;
    gpucc->udelay(gpucc->ctx, 1);
    value = gpucc->read(gpucc->ctx, YUDI_GX_GDSCR_OFFSET);
    gpucc->write(gpucc->ctx, YUDI_GX_GDSCR_OFFSET, value | GDSC_SW_COLLAPSE);
    gpucc->udelay(gpucc->ctx, 1);
    timeout = poll_power(gpucc, 0, &out->timed_out);

    /* The stock regulator asserts CLAMP_IO after the poll even on timeout. */
    value = gpucc->read(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET);
    gpucc->write(gpucc->ctx, YUDI_GX_DOMAIN_OFFSET, value | DOMAIN_CLAMP_IO);
    if (timeout) return YUDI_GX_TIMEOUT;
    out->enabled = 0;
    return YUDI_GX_OK;
}
