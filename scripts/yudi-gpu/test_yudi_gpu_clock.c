// Host tests for the two deliberately scoped GPUCC branch gates.
#include "yudi_gpu_clock.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t regs[0xa000 / 4];
    uint32_t writes[16];
    uint32_t values[16];
    unsigned write_count;
    unsigned reads;
    unsigned delays;
    unsigned one_us_delays;
    unsigned ten_us_delays;
    uint32_t last_delay_us;
    int force_halt_off;
    int force_noc_fsm_on;
} Fake;

static uint32_t fake_read(void *ctx, uint32_t offset)
{
    Fake *f = (Fake *)ctx;
    assert((offset & 3) == 0 && offset < sizeof(f->regs));
    ++f->reads;
    if (offset == YUDI_GPU_SMMU_HLOS1_CLK_OFFSET) {
        if (f->force_halt_off)
            return f->regs[offset / 4] | YUDI_GPU_BRANCH_CLK_OFF;
        if (f->force_noc_fsm_on)
            return (f->regs[offset / 4] & ~YUDI_GPU_BRANCH_STATUS_MASK) |
                   YUDI_GPU_BRANCH_NOC_FSM_ON;
    }
    return f->regs[offset / 4];
}

static void fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    Fake *f = (Fake *)ctx;
    assert((offset & 3) == 0 && offset < sizeof(f->regs));
    assert(f->write_count < sizeof(f->writes) / sizeof(f->writes[0]));
    f->writes[f->write_count] = offset;
    f->values[f->write_count] = value;
    ++f->write_count;
    f->regs[offset / 4] = value;
    /* Successful branch enable clears CLK_OFF in hardware. The timeout
     * test overrides this through force_halt_off in fake_read(). */
    if (offset == YUDI_GPU_SMMU_HLOS1_CLK_OFFSET &&
        (value & YUDI_GPU_BRANCH_ENABLE))
        f->regs[offset / 4] &= ~YUDI_GPU_BRANCH_CLK_OFF;
}

static void fake_delay(void *ctx, uint32_t us)
{
    Fake *f = (Fake *)ctx;
    ++f->delays;
    if (us == 1) ++f->one_us_delays;
    if (us == 10) ++f->ten_us_delays;
    f->last_delay_us = us;
}

static YudiMmio fake_mmio(Fake *f)
{
    YudiMmio io;
    memset(&io, 0, sizeof(io));
    io.read = fake_read;
    io.write = fake_write;
    io.udelay = fake_delay;
    io.ctx = f;
    return io;
}

static void test_ahb_rmw_and_delay_without_halt_judgment(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_AHB_CLK_OFFSET / 4] = 0x80004220u;
    YudiMmio io = fake_mmio(&f);

    assert(yudi_gpu_ahb_enable(&io) == 1);
    assert(f.write_count == 1);
    assert(f.writes[0] == YUDI_GPU_AHB_CLK_OFFSET);
    assert(f.values[0] == 0x80004221u);
    assert(f.delays == 1 && f.last_delay_us == 10);

    f.write_count = 0;
    f.delays = 0;
    assert(yudi_gpu_ahb_enable(&io) == 0);
    assert(f.write_count == 0);
    assert(f.delays == 0);

    f.regs[YUDI_GPU_AHB_CLK_OFFSET / 4] = 0x80004221u;
    assert(yudi_gpu_ahb_disable(&io) == 0);
    assert(f.write_count == 1);
    assert(f.values[0] == 0x80004220u);
    assert(f.delays == 1 && f.last_delay_us == 10);
}

static void test_smmu_polls_and_accepts_clk_off_clear(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] = 0x80000000u;
    YudiMmio io = fake_mmio(&f);

    assert(yudi_gpu_smmu_hlos1_enable(&io) == 1);
    assert(f.write_count == 1);
    assert(f.writes[0] == YUDI_GPU_SMMU_HLOS1_CLK_OFFSET);
    assert(f.values[0] == 0x80000001u);
    assert(f.reads >= 2);

    f.write_count = 0;
    f.delays = f.one_us_delays = f.ten_us_delays = 0;
    assert(yudi_gpu_smmu_hlos1_enable(&io) == 0);
    assert(f.write_count == 0);
    assert(f.one_us_delays == 0); /* first status read is already ready */

    assert(yudi_gpu_smmu_hlos1_disable(&io) == 0);
    assert(f.write_count == 1);
    assert(f.values[0] == 0u);
    assert(f.ten_us_delays == 1 && f.last_delay_us == 10);

    /* NOC FSM ON is accepted even if CLK_OFF remains set. */
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] = 0x80000000u;
    f.force_noc_fsm_on = 1;
    io = fake_mmio(&f);
    assert(yudi_gpu_smmu_hlos1_enable(&io) == 1);
}

static void test_smmu_timeout_rolls_back_only_its_own_request(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] = 0x80000000u;
    f.force_halt_off = 1;
    YudiMmio io = fake_mmio(&f);

    assert(yudi_gpu_smmu_hlos1_enable(&io) == -5);
    assert(f.write_count == 2);
    assert(f.values[0] == 0x80000001u);
    assert(f.writes[1] == YUDI_GPU_SMMU_HLOS1_CLK_OFFSET);
    assert(f.values[1] == 0x80000000u);
    assert(f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] == 0x80000000u);
    /* initial + exactly 200 poll reads + fresh-value read before rollback */
    assert(f.reads == 202);
    assert(f.one_us_delays == 200);
    assert(f.ten_us_delays == 1); /* rollback follows voted-disable timing */

    /* A pre-existing enable request is not ours to clear on timeout. */
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] = 0x80000001u;
    f.force_halt_off = 1;
    io = fake_mmio(&f);
    assert(yudi_gpu_smmu_hlos1_enable(&io) == -5);
    assert(f.write_count == 0);
    assert(f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] == 0x80000001u);
}

static void test_invalid_io_is_rejected(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiMmio io = fake_mmio(&f);

    assert(yudi_gpu_ahb_enable(NULL) == -1);
    assert(yudi_gpu_smmu_hlos1_enable(NULL) == -1);
    io.write = NULL;
    assert(yudi_gpu_ahb_enable(&io) == -1);
    assert(yudi_gpu_smmu_hlos1_enable(&io) == -1);
    assert(yudi_gpu_ahb_disable(&io) == -1);
    assert(yudi_gpu_smmu_hlos1_disable(&io) == -1);
    io = fake_mmio(&f);
    io.udelay = NULL;
    f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] = 1u;
    assert(yudi_gpu_smmu_hlos1_disable(&io) == -1);
    assert(f.write_count == 0); /* no write without required delay */
    assert(f.regs[YUDI_GPU_SMMU_HLOS1_CLK_OFFSET / 4] == 1u);
}

static void test_ahb_trace_samples_before_and_after_one_write(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_AHB_CLK_OFFSET / 4] = 0x80004220u;
    f.regs[YUDI_GPU_CRC_AHB_CLK_OFFSET / 4] = 0x80004220u;
    f.regs[YUDI_GPU_CX_APB_CLK_OFFSET / 4] = 0x80000000u;
    YudiAhbTrace trace;
    memset(&trace, 0xa5, sizeof(trace));
    YudiMmio io = fake_mmio(&f);

    assert(yudi_gpu_ahb_trace(&io, &trace) == 1);
    assert(trace.rc == 1 && trace.write_count == 1);
    assert(trace.before == 0x80004220u);
    assert(trace.write_value == 0x80004221u);
    assert(trace.crc_before == 0x80004220u);
    assert(trace.cx_apb_before == 0x80000000u);
    assert(trace.crc_after == 0x80004220u);
    assert(trace.cx_apb_after == 0x80000000u);
    assert(trace.sample_count == 7);
    const uint32_t expected_us[7] = {0, 1, 10, 50, 100, 500, 1000};
    const uint32_t expected_delay[6] = {1, 9, 40, 50, 400, 500};
    for (unsigned i = 0; i < 7; ++i) {
        assert(trace.sample_us[i] == expected_us[i]);
        assert(trace.samples[i] == 0x80004221u);
    }
    for (unsigned i = 0; i < 6; ++i)
        assert(trace.delays[i] == expected_delay[i]);
    assert(f.write_count == 1);
    assert(f.writes[0] == YUDI_GPU_AHB_CLK_OFFSET);
    assert(f.values[0] == 0x80004221u);
    assert(f.delays == 6);
}

static void test_ahb_trace_existing_request_is_only_sampled(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    f.regs[YUDI_GPU_AHB_CLK_OFFSET / 4] = 0x00000001u;
    YudiAhbTrace trace;
    memset(&trace, 0, sizeof(trace));
    YudiMmio io = fake_mmio(&f);

    assert(yudi_gpu_ahb_trace(&io, &trace) == 0);
    assert(trace.rc == 0 && trace.write_count == 0 && trace.sample_count == 7);
    assert(trace.samples[0] == 1u && trace.sample_us[0] == 0);
    assert(f.write_count == 0 && f.delays == 6);
}

static void test_ahb_trace_rejects_missing_delay_before_write(void)
{
    Fake f;
    memset(&f, 0, sizeof(f));
    YudiAhbTrace trace;
    memset(&trace, 0, sizeof(trace));
    YudiMmio io = fake_mmio(&f);
    io.udelay = NULL;

    assert(yudi_gpu_ahb_trace(&io, &trace) == -1);
    assert(trace.rc == -1 && trace.write_count == 0);
    assert(f.write_count == 0 && f.delays == 0);
}

int main(void)
{
    test_ahb_rmw_and_delay_without_halt_judgment();
    test_smmu_polls_and_accepts_clk_off_clear();
    test_smmu_timeout_rolls_back_only_its_own_request();
    test_invalid_io_is_rejected();
    test_ahb_trace_samples_before_and_after_one_write();
    test_ahb_trace_existing_request_is_only_sampled();
    test_ahb_trace_rejects_missing_delay_before_write();
    puts("PASS: GPU AHB delay/trace and SMMU voted-branch polling/rollback");
    return 0;
}
