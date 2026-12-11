#include "yudi_gpu_ahb_variant.h"

#include <stddef.h>

static const uint32_t kSampleUs[YUDI_AHB_VARIANT_SAMPLE_COUNT] = {
    0u, 1u, 10u, 50u, 100u, 1000u};

static const uint32_t kContextOffsets[YUDI_AHB_VARIANT_CONTEXT_COUNT] = {
    0x9120u, 0x912cu, 0x9148u, 0x93e8u, 0x9108u, 0x910cu};

/* Stage 16C step notifier: a NULL observer turns every call into a no-op. */
typedef struct {
    YudiAhbVariantObserver observer;
    void *ctx;
    YudiAhbVariantResult *out;
} AhbNotify;

static void notify_step(const AhbNotify *notify, unsigned step)
{
    if (notify->observer)
        notify->observer(notify->ctx, step, notify->out);
}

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

static void read_context(const YudiMmio *io, uint32_t *values)
{
    for (unsigned i = 0; i < YUDI_AHB_VARIANT_CONTEXT_COUNT; ++i)
        values[i] = rd(io, kContextOffsets[i]);
}

/* Restore the exact baseline word and compare the software-owned bit0 only:
 * BIT(31) is live status and BIT(22) is guaranteed clear by the guard. */
static void restore_raw(const YudiMmio *io, uint32_t raw)
{
    wr(io, YUDI_AHB_VARIANT_REG, raw);
}

int yudi_gpu_ahb_variant_run_observed(const YudiMmio *gpucc,
                                      YudiAhbVariantObserver observer,
                                      void *observer_ctx,
                                      YudiAhbVariantResult *out)
{
    AhbNotify notify;
    unsigned i;

    if (!valid(gpucc) || !out)
        return YUDI_AHB_VARIANT_INVALID;

    __builtin_memset(out, 0, sizeof(*out));
    notify.observer = observer;
    notify.ctx = observer_ctx;
    notify.out = out;
    notify_step(&notify, YUDI_AHB_VARIANT_STEP_ENTER);

    out->raw = rd(gpucc, YUDI_AHB_VARIANT_REG);
    out->already_set = (out->raw & YUDI_AHB_VARIANT_ENABLE) != 0;
    out->force_off = (out->raw & YUDI_AHB_VARIANT_CLK_DIS) != 0;
    out->first_after_write = out->raw;
    out->repeat_stuck = out->already_set;
    out->after_restore = out->raw;
    out->restored = 1;

    for (i = 0; i < YUDI_AHB_VARIANT_CONTEXT_COUNT; ++i)
        out->context_offsets[i] = kContextOffsets[i];
    read_context(gpucc, out->context_before);
    notify_step(&notify, YUDI_AHB_VARIANT_STEP_BASELINE);

    /* Existing owner or force-off: observe only, never write. */
    if (out->already_set || out->force_off) {
        read_context(gpucc, out->context_after);
        for (i = 0; i < YUDI_AHB_VARIANT_CONTEXT_COUNT; ++i)
            if (out->context_before[i] != out->context_after[i])
                ++out->context_changed;
        notify_step(&notify, YUDI_AHB_VARIANT_STEP_RESTORED);
        return YUDI_AHB_VARIANT_OK;
    }

    out->write_value = out->raw | YUDI_AHB_VARIANT_ENABLE;

    /* 32-bit write, read, write again, then six bounded samples. The former
     * 8-bit and 16-bit variants are deliberately absent: session B19D3C1E
     * showed that the 8-bit write to this register hard-resets the SoC. */
    notify_step(&notify, YUDI_AHB_VARIANT_STEP_REPEAT_BEFORE);
    wr(gpucc, YUDI_AHB_VARIANT_REG, out->write_value);
    ++out->write_count;
    out->first_after_write = rd(gpucc, YUDI_AHB_VARIANT_REG);
    wr(gpucc, YUDI_AHB_VARIANT_REG, out->write_value);
    ++out->write_count;
    for (i = 0; i < YUDI_AHB_VARIANT_SAMPLE_COUNT; ++i) {
        if (i)
            delay(gpucc, kSampleUs[i] - kSampleUs[i - 1u]);
        out->sample_us[i] = kSampleUs[i];
        out->samples[i] = rd(gpucc, YUDI_AHB_VARIANT_REG);
        ++out->sample_count;
    }
    out->repeat_stuck =
        (out->samples[YUDI_AHB_VARIANT_SAMPLE_COUNT - 1u] &
         YUDI_AHB_VARIANT_ENABLE) != 0;
    restore_raw(gpucc, out->raw);
    ++out->write_count;
    notify_step(&notify, YUDI_AHB_VARIANT_STEP_REPEAT_AFTER);

    out->after_restore = rd(gpucc, YUDI_AHB_VARIANT_REG);
    out->restored =
        ((out->after_restore ^ out->raw) & YUDI_AHB_VARIANT_ENABLE) == 0;

    read_context(gpucc, out->context_after);
    for (i = 0; i < YUDI_AHB_VARIANT_CONTEXT_COUNT; ++i)
        if (out->context_before[i] != out->context_after[i])
            ++out->context_changed;

    notify_step(&notify, YUDI_AHB_VARIANT_STEP_RESTORED);
    return out->restored ? YUDI_AHB_VARIANT_OK : YUDI_AHB_VARIANT_RESTORE;
}

int yudi_gpu_ahb_variant_run(const YudiMmio *gpucc,
                             YudiAhbVariantResult *out)
{
    return yudi_gpu_ahb_variant_run_observed(gpucc, NULL, NULL, out);
}
