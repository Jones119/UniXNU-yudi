#include "yudi_gpu_clock.h"

static uint32_t rd(const YudiMmio *io, uint32_t offset)
{
    return io->read(io->ctx, offset);
}

static void wr(const YudiMmio *io, uint32_t offset, uint32_t value)
{
    io->write(io->ctx, offset, value);
}

static int valid(const YudiMmio *io, bool delay)
{
    return io && io->read && io->write && (!delay || io->udelay);
}

int yudi_gpu_ahb_trace(const YudiMmio *gpucc, YudiAhbTrace *trace)
{
    static const uint32_t sample_us[YUDI_AHB_TRACE_SAMPLES] = {
        0, 1, 10, 50, 100, 500, 1000
    };
    unsigned i;
    int changed = 0;

    if (!trace) return -1;
    trace->rc = 0;
    trace->write_count = 0;
    trace->sample_count = 0;
    trace->before = 0;
    trace->write_value = 0;
    trace->crc_before = 0;
    trace->crc_after = 0;
    trace->cx_apb_before = 0;
    trace->cx_apb_after = 0;
    for (i = 0; i < YUDI_AHB_TRACE_SAMPLES; ++i) {
        trace->sample_us[i] = sample_us[i];
        trace->samples[i] = 0;
        if (i + 1 < YUDI_AHB_TRACE_SAMPLES)
            trace->delays[i] = sample_us[i + 1] - sample_us[i];
    }
    if (!valid(gpucc, true)) {
        trace->rc = -1;
        return -1;
    }

    trace->before = rd(gpucc, YUDI_GPU_AHB_CLK_OFFSET);
    trace->crc_before = rd(gpucc, YUDI_GPU_CRC_AHB_CLK_OFFSET);
    trace->cx_apb_before = rd(gpucc, YUDI_GPU_CX_APB_CLK_OFFSET);
    if (!(trace->before & YUDI_GPU_BRANCH_ENABLE)) {
        trace->write_value = trace->before | YUDI_GPU_BRANCH_ENABLE;
        wr(gpucc, YUDI_GPU_AHB_CLK_OFFSET, trace->write_value);
        trace->write_count = 1;
        changed = 1;
    }

    /* sample 0 is the first read after the write barrier (or the existing
     * request when no write was needed); later samples use cumulative
     * target times through bounded incremental delays. */
    for (i = 0; i < YUDI_AHB_TRACE_SAMPLES; ++i) {
        trace->samples[i] = rd(gpucc, YUDI_GPU_AHB_CLK_OFFSET);
        ++trace->sample_count;
        if (i + 1 < YUDI_AHB_TRACE_SAMPLES)
            gpucc->udelay(gpucc->ctx, trace->delays[i]);
    }
    trace->crc_after = rd(gpucc, YUDI_GPU_CRC_AHB_CLK_OFFSET);
    trace->cx_apb_after = rd(gpucc, YUDI_GPU_CX_APB_CLK_OFFSET);
    trace->rc = changed;
    return changed;
}

int yudi_gpu_ahb_enable(const YudiMmio *gpucc)
{
    uint32_t value;
    if (!valid(gpucc, true)) return -1;

    value = rd(gpucc, YUDI_GPU_AHB_CLK_OFFSET);
    if (value & YUDI_GPU_BRANCH_ENABLE) return 0;
    wr(gpucc, YUDI_GPU_AHB_CLK_OFFSET, value | YUDI_GPU_BRANCH_ENABLE);
    gpucc->udelay(gpucc->ctx, YUDI_GPU_AHB_HALT_DELAY_US);
    return 1;
}

int yudi_gpu_ahb_disable(const YudiMmio *gpucc)
{
    uint32_t value;
    if (!valid(gpucc, true)) return -1;

    value = rd(gpucc, YUDI_GPU_AHB_CLK_OFFSET);
    if (!(value & YUDI_GPU_BRANCH_ENABLE)) return 0;
    wr(gpucc, YUDI_GPU_AHB_CLK_OFFSET, value & ~YUDI_GPU_BRANCH_ENABLE);
    gpucc->udelay(gpucc->ctx, YUDI_GPU_AHB_HALT_DELAY_US);
    return 0;
}

int yudi_gpu_smmu_hlos1_enable(const YudiMmio *gpucc)
{
    uint32_t value;
    unsigned i;
    bool changed;
    if (!valid(gpucc, true)) return -1;

    value = rd(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET);
    changed = !(value & YUDI_GPU_BRANCH_ENABLE);
    if (changed)
        wr(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET,
           value | YUDI_GPU_BRANCH_ENABLE);

    for (i = 0; i < YUDI_GPU_BRANCH_POLLS; ++i) {
        const uint32_t status = rd(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET);
        const uint32_t masked = status & YUDI_GPU_BRANCH_STATUS_MASK;
        if (!(masked & YUDI_GPU_BRANCH_CLK_OFF) ||
            masked == YUDI_GPU_BRANCH_NOC_FSM_ON)
            return changed ? 1 : 0;
        gpucc->udelay(gpucc->ctx, YUDI_GPU_BRANCH_POLL_DELAY_US);
    }

    if (changed) {
        /* Preserve all other bits and do not clear a pre-existing request. */
        value = rd(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET);
        wr(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET,
           value & ~YUDI_GPU_BRANCH_ENABLE);
        gpucc->udelay(gpucc->ctx, YUDI_GPU_AHB_HALT_DELAY_US);
    }
    return -5;
}

int yudi_gpu_smmu_hlos1_disable(const YudiMmio *gpucc)
{
    uint32_t value;
    if (!valid(gpucc, true)) return -1;

    value = rd(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET);
    if (!(value & YUDI_GPU_BRANCH_ENABLE)) return 0;
    /* BRANCH_HALT_VOTED + disable uses the 10 us delayed path. */
    wr(gpucc, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET,
       value & ~YUDI_GPU_BRANCH_ENABLE);
    gpucc->udelay(gpucc->ctx, YUDI_GPU_AHB_HALT_DELAY_US);
    return 0;
}
