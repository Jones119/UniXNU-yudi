/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_branch_probe.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(x)                                                              \
    do {                                                                      \
        if (!(x)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);               \
            ++failures;                                                       \
        }                                                                     \
    } while (0)

enum { FREQ, MEMNOC, AHB, GX, REG_COUNT };

static const uint32_t kOffsets[REG_COUNT] = {
    YUDI_BRANCH_PROBE_FREQ_MEASURE,
    YUDI_BRANCH_PROBE_MEMNOC_GFX,
    YUDI_BRANCH_PROBE_AHB,
    YUDI_BRANCH_PROBE_GX_GMU,
};

typedef struct {
    uint32_t off;
    uint32_t val;
} Write;

typedef struct {
    uint32_t regs[REG_COUNT];
    int sticky[REG_COUNT];
    int ignore_restore[REG_COUNT];
    unsigned writes;
    Write w[32];
    unsigned gx_writes;
    unsigned clk_dis_writes;
} Fake;

typedef struct {
    Fake *f;
} Ctx;

static int idx(uint32_t off)
{
    for (int i = 0; i < REG_COUNT; ++i)
        if (kOffsets[i] == off)
            return i;
    return -1;
}

static uint32_t fake_read(void *ctx, uint32_t off)
{
    Fake *f = ((Ctx *)ctx)->f;
    const int i = idx(off);
    return i < 0 ? 0xffffffffu : f->regs[i];
}

static void fake_write(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = ((Ctx *)ctx)->f;
    const int i = idx(off);

    if (f->writes < 32)
        f->w[f->writes] = (Write){off, value};
    ++f->writes;
    if (off == YUDI_BRANCH_PROBE_GX_GMU)
        ++f->gx_writes;
    if (value & YUDI_BRANCH_PROBE_CLK_DIS)
        ++f->clk_dis_writes;
    if (i < 0)
        return;

    if (f->ignore_restore[i] && !(value & YUDI_BRANCH_PROBE_ENABLE)) {
        /* The register refuses the restore value: bit0 stays 1. */
        f->regs[i] |= YUDI_BRANCH_PROBE_ENABLE;
        return;
    }
    if (!f->sticky[i])
        return; /* a hardware-managed branch drops the write */
    f->regs[i] = value;
    if (off == YUDI_BRANCH_PROBE_FREQ_MEASURE) {
        if (value & YUDI_BRANCH_PROBE_ENABLE)
            f->regs[i] &= ~YUDI_BRANCH_PROBE_CLK_OFF;
        else
            f->regs[i] |= YUDI_BRANCH_PROBE_CLK_OFF;
    }
}

static void fake_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static void setup(Fake *f, Ctx *c, YudiMmio *io)
{
    memset(f, 0, sizeof(*f));
    f->regs[FREQ] = 0x80000000u; /* off, CLK_OFF=1 */
    f->regs[MEMNOC] = 0x00004220u; /* running, bit0=0 */
    f->regs[AHB] = 0x00000000u;    /* running, bit0=0 */
    f->regs[GX] = 0x80000000u;     /* GX clock off */
    f->sticky[FREQ] = 1;
    f->sticky[MEMNOC] = 1;
    f->sticky[AHB] = 0;
    c->f = f;
    io->read = fake_read;
    io->write = fake_write;
    io->udelay = fake_udelay;
    io->ctx = c;
}

static unsigned writes_to(const Fake *f, uint32_t off)
{
    unsigned n = 0;
    for (unsigned i = 0; i < f->writes && i < 32; ++i)
        if (f->w[i].off == off)
            ++n;
    return n;
}

static void test_control_holds_and_ahb_refuses_bit0(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.gx_gmu_raw == 0x80000000u);
    CHECK(r.gx_gmu_clk_off == 1);
    CHECK(r.control_ok == 1);
    CHECK(r.aborted == 0);

    CHECK(r.freq.probed == 1);
    CHECK(r.freq.stuck == 1);
    CHECK(r.freq.clk_off_before == 1);
    CHECK(r.freq.clk_off_held == 0);
    CHECK(r.freq.clk_off_restored == 1);
    CHECK(r.freq.after_restore == 0x80000000u);
    CHECK(r.freq.restored == 1);

    CHECK(r.memnoc.probed == 1);
    CHECK(r.memnoc.stuck == 1);
    CHECK(r.memnoc.restored == 1);

    CHECK(r.ahb.probed == 1);
    CHECK(r.ahb.stuck == 0);
    CHECK(r.ahb.clk_off_before == 0);
    CHECK(r.ahb.clk_off_held == 0);
    CHECK(r.ahb.after_restore == 0x00000000u);
    CHECK(r.ahb.restored == 1);

    CHECK(writes_to(&f, YUDI_BRANCH_PROBE_FREQ_MEASURE) == 2u);
    CHECK(writes_to(&f, YUDI_BRANCH_PROBE_MEMNOC_GFX) == 2u);
    CHECK(writes_to(&f, YUDI_BRANCH_PROBE_AHB) == 2u);
    CHECK(f.gx_writes == 0u);
    CHECK(f.clk_dis_writes == 0u);
    /* Restore returns every channel to its baseline value. */
    CHECK(f.regs[FREQ] == 0x80000000u);
    CHECK(f.regs[MEMNOC] == 0x00004220u);
    CHECK(f.regs[AHB] == 0x00000000u);
}

static void test_memnoc_refused_while_ahb_holds(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);
    f.sticky[MEMNOC] = 0;
    f.sticky[AHB] = 1;

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.control_ok == 1);
    CHECK(r.memnoc.stuck == 0);
    CHECK(r.memnoc.restored == 1);
    CHECK(r.ahb.stuck == 1);
    CHECK(r.ahb.restored == 1);
}

static void test_control_failure_aborts_before_branches(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);
    f.sticky[FREQ] = 0;

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.control_ok == 0);
    CHECK(r.aborted == 1);
    CHECK(r.freq.probed == 1);
    CHECK(r.freq.stuck == 0);
    CHECK(r.memnoc.probed == 0);
    CHECK(r.memnoc.write_count == 0u);
    CHECK(r.ahb.probed == 0);
    CHECK(r.ahb.write_count == 0u);
    /* Only the control channel was written and restored. */
    CHECK(f.writes == 2u);
    CHECK(writes_to(&f, YUDI_BRANCH_PROBE_MEMNOC_GFX) == 0u);
    CHECK(writes_to(&f, YUDI_BRANCH_PROBE_AHB) == 0u);
}

static void test_already_set_control_is_never_written(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);
    f.regs[FREQ] = 0x80000001u; /* another owner already requested it */

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.freq.already_set == 1);
    CHECK(r.freq.probed == 0);
    CHECK(r.freq.write_count == 0u);
    CHECK(r.freq.sample_count == 1u);
    CHECK(r.freq.stuck == 1);
    CHECK(r.control_ok == 0);
    CHECK(r.aborted == 1);
    CHECK(f.writes == 0u);
    CHECK(f.regs[FREQ] == 0x80000001u);
}

static void test_force_off_control_is_never_written(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);
    /* CLK_DIS (BIT(22)) set: writing bit0 could force the branch off. */
    f.regs[FREQ] = 0x80400000u;

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.freq.force_off == 1);
    CHECK(r.freq.probed == 0);
    CHECK(r.aborted == 1);
    CHECK(f.writes == 0u);

    /* Same guard on a non-control channel: it skips only that channel. */
    setup(&f, &c, &io);
    f.regs[MEMNOC] = 0x00404220u;
    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.control_ok == 1);
    CHECK(r.memnoc.force_off == 1);
    CHECK(r.memnoc.probed == 0);
    CHECK(r.memnoc.write_count == 0u);
    CHECK(r.ahb.probed == 1);
    CHECK(f.clk_dis_writes == 0u);
}

static void test_restore_mismatch_is_reported(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);
    f.ignore_restore[AHB] = 1;

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_RESTORE);
    CHECK(r.freq.restored == 1);
    CHECK(r.memnoc.restored == 1);
    CHECK(r.ahb.restored == 0);
    CHECK((r.ahb.after_restore & YUDI_BRANCH_PROBE_ENABLE) == 1u);
}

static void test_samples_and_write_values(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_branch_probe_run(&io, &r) == YUDI_BRANCH_PROBE_OK);
    CHECK(r.freq.sample_count == YUDI_BRANCH_PROBE_SAMPLE_COUNT);
    CHECK(r.freq.sample_us[0] == 0u);
    CHECK(r.freq.sample_us[1] == 1u);
    CHECK(r.freq.sample_us[2] == 10u);
    CHECK(r.freq.sample_us[3] == 50u);
    CHECK(r.freq.sample_us[4] == 100u);
    CHECK(r.freq.write_value == 0x80000001u);
    CHECK(r.memnoc.write_value == 0x00004221u);
    CHECK(r.ahb.write_value == 0x00000001u);
    CHECK(r.ahb.sample_count == YUDI_BRANCH_PROBE_SAMPLE_COUNT);

    /* Every write in the sequence leaves CLK_DIS clear and never touches GX. */
    for (unsigned i = 0; i < f.writes && i < 32; ++i) {
        CHECK((f.w[i].val & YUDI_BRANCH_PROBE_CLK_DIS) == 0u);
        CHECK(f.w[i].off != YUDI_BRANCH_PROBE_GX_GMU);
    }
}

static void test_invalid_inputs(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiBranchProbeResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_branch_probe_run(NULL, &r) == YUDI_BRANCH_PROBE_INVALID);
    CHECK(yudi_gpu_branch_probe_run(&io, NULL) == YUDI_BRANCH_PROBE_INVALID);

    YudiMmio no_read = io;
    no_read.read = NULL;
    CHECK(yudi_gpu_branch_probe_run(&no_read, &r) ==
          YUDI_BRANCH_PROBE_INVALID);

    YudiMmio no_write = io;
    no_write.write = NULL;
    CHECK(yudi_gpu_branch_probe_run(&no_write, &r) ==
          YUDI_BRANCH_PROBE_INVALID);
}

int main(void)
{
    test_control_holds_and_ahb_refuses_bit0();
    test_memnoc_refused_while_ahb_holds();
    test_control_failure_aborts_before_branches();
    test_already_set_control_is_never_written();
    test_force_off_control_is_never_written();
    test_restore_mismatch_is_reported();
    test_samples_and_write_values();
    test_invalid_inputs();
    if (failures) {
        printf("FAIL: yudi gpu branch probe (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gpu branch probe\n");
    return 0;
}
