/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_rcg_probe.h"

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

enum { GMU_CMD, GMU_CFG, XO_CMD, XO_CFG, REG_COUNT };

static const uint32_t kOffsets[REG_COUNT] = {
    YUDI_RCG_PROBE_GMU_CMD, YUDI_RCG_PROBE_GMU_CFG,
    YUDI_RCG_PROBE_XO_CMD, YUDI_RCG_PROBE_XO_CFG,
};

typedef struct {
    uint32_t regs[REG_COUNT];
    int rcg_takes;
    int tap_ignores_row;
    int update_stuck;
    int root_off_stuck;
    int cfg_write_ignored;
    int measure_fails;
    unsigned writes;
    uint32_t write_offsets[64];
    uint32_t write_values[64];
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

    if (f->writes < 64) {
        f->write_offsets[f->writes] = off;
        f->write_values[f->writes] = value;
    }
    ++f->writes;
    if (i < 0)
        return;

    if (off == kOffsets[GMU_CFG] || off == kOffsets[XO_CFG]) {
        const int is_gmu = off == kOffsets[GMU_CFG];
        const uint32_t want_src =
            is_gmu ? YUDI_RCG_PROBE_GMU_SRC : YUDI_RCG_PROBE_XO_SRC;
        const uint32_t want_div =
            is_gmu ? YUDI_RCG_PROBE_GMU_PRE_DIV : YUDI_RCG_PROBE_XO_PRE_DIV;
        if (f->cfg_write_ignored) {
            f->regs[i] = value | (1u << 21);
            return;
        }
        f->regs[i] = value;
        f->rcg_takes =
            ((value & YUDI_RCG_PROBE_CFG_SRC_DIV_MASK) == want_div) &&
            (((value >> YUDI_RCG_PROBE_CFG_SRC_SEL_SHIFT) & 7u) == want_src) &&
            (value & YUDI_RCG_PROBE_CFG_HW_CLK_CTRL);
        return;
    }

    f->regs[i] = value;
    if (value & YUDI_RCG_PROBE_CMD_UPDATE) {
        if (!f->update_stuck)
            f->regs[i] &= ~YUDI_RCG_PROBE_CMD_UPDATE;
    }
    if (value & YUDI_RCG_PROBE_CMD_ROOT_EN) {
        if (!f->root_off_stuck)
            f->regs[i] &= ~YUDI_RCG_PROBE_CMD_ROOT_OFF;
    }
}

static void fake_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static int fake_measure(void *ctx, unsigned source, uint64_t *hz)
{
    Fake *f = ((Ctx *)ctx)->f;
    if (f->measure_fails)
        return -1;
    if (source == YUDI_RCG_PROBE_SRC_CXO) {
        *hz = 19200000ull;
        return 0;
    }
    if (source == YUDI_RCG_PROBE_SRC_CX_GMU) {
        *hz = (f->rcg_takes && !f->tap_ignores_row) ? 200000000ull
                                                    : 19200000ull;
        return 0;
    }
    if (source == YUDI_RCG_PROBE_SRC_GX_GMU) {
        *hz = 0ull;
        return 0;
    }
    return -1;
}

static void setup(Fake *f, Ctx *c, YudiMmio *io)
{
    memset(f, 0, sizeof(*f));
    c->f = f;
    io->read = fake_read;
    io->write = fake_write;
    io->udelay = fake_udelay;
    io->ctx = c;
}

static void test_programs_gmu_and_xo_rows(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_OK);
    CHECK(r.rate_before_rc == 0);
    CHECK(r.cxo_before_hz == 19200000ull);
    CHECK(r.cx_gmu_before_hz == 19200000ull);
    CHECK(r.gx_gmu_before_hz == 0ull);
    CHECK(r.gmu.root_rc == 0);
    CHECK(r.gmu.cfg_rc == 0);
    CHECK((r.gmu.cfg_programmed & YUDI_RCG_PROBE_CFG_SRC_DIV_MASK) ==
          YUDI_RCG_PROBE_GMU_PRE_DIV);
    CHECK(((r.gmu.cfg_programmed >> YUDI_RCG_PROBE_CFG_SRC_SEL_SHIFT) & 7u) ==
          YUDI_RCG_PROBE_GMU_SRC);
    CHECK(r.gmu.cfg_programmed & YUDI_RCG_PROBE_CFG_HW_CLK_CTRL);
    CHECK(r.cx_gmu_after_hz == 200000000ull);
    CHECK((r.xo.cfg_programmed & YUDI_RCG_PROBE_CFG_SRC_DIV_MASK) ==
          YUDI_RCG_PROBE_XO_PRE_DIV);
    CHECK(r.cxo_after_hz == 19200000ull);
    CHECK(r.restored == 1);
    CHECK(f.regs[GMU_CMD] == 0u);
    CHECK(f.regs[GMU_CFG] == 0u);
    CHECK(f.regs[XO_CMD] == 0u);
    CHECK(f.regs[XO_CFG] == 0u);

    for (unsigned i = 0; i < f.writes && i < 64; ++i)
        CHECK(idx(f.write_offsets[i]) >= 0);
}

static void test_update_timeout_still_restores(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);
    f.update_stuck = 1;

    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_UPDATE_TIMEOUT);
    CHECK(r.restored == 1);
    CHECK(f.regs[GMU_CFG] == 0u);
    CHECK(f.regs[XO_CFG] == 0u);
}

static void test_root_timeout_still_restores(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);
    f.root_off_stuck = 1;
    f.regs[GMU_CMD] = YUDI_RCG_PROBE_CMD_ROOT_OFF;
    f.regs[XO_CMD] = YUDI_RCG_PROBE_CMD_ROOT_OFF;

    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_ROOT_TIMEOUT);
    CHECK(r.restored == 1);
    CHECK(f.regs[GMU_CFG] == 0u);
}

static void test_restore_mismatch_is_reported(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);
    f.cfg_write_ignored = 1;

    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_RESTORE);
    CHECK(r.restored == 0);
}

static void test_tap_failure_is_recorded_not_fatal(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);
    f.measure_fails = 1;

    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_OK);
    CHECK(r.rate_before_rc == -1);
    CHECK(r.rate_gmu_rc == -1);
    CHECK(r.rate_xo_rc == -1);
    CHECK(r.restored == 1);
}

static void test_ignored_row_keeps_tap_and_reports_restore(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);
    /* The cfg reads back correctly but the tap never follows the row. */
    f.tap_ignores_row = 1;

    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_OK);
    CHECK(r.cx_gmu_after_hz == 19200000ull);
    CHECK(r.restored == 1);
}

static void test_invalid_inputs(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_rcg_probe_run(NULL, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_INVALID);
    CHECK(yudi_gpu_rcg_probe_run(&io, NULL, &c, &r) ==
          YUDI_RCG_PROBE_INVALID);
    CHECK(yudi_gpu_rcg_probe_run(&io, fake_measure, &c, NULL) ==
          YUDI_RCG_PROBE_INVALID);

    YudiMmio no_read = io;
    no_read.read = NULL;
    CHECK(yudi_gpu_rcg_probe_run(&no_read, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_INVALID);
    YudiMmio no_write = io;
    no_write.write = NULL;
    CHECK(yudi_gpu_rcg_probe_run(&no_write, fake_measure, &c, &r) ==
          YUDI_RCG_PROBE_INVALID);
}

typedef struct {
    unsigned count;
    unsigned steps[32];
    YudiRcgProbeResult partial[32];
} Recorder;

static void record_step(void *ctx, unsigned step,
                        const YudiRcgProbeResult *partial)
{
    Recorder *rec = (Recorder *)ctx;

    if (rec->count < 32) {
        rec->steps[rec->count] = step;
        rec->partial[rec->count] = *partial;
    }
    ++rec->count;
}

static void check_sequence(const Recorder *rec, const unsigned *want,
                           unsigned count)
{
    CHECK(rec->count == count);
    for (unsigned i = 0; i < count && i < rec->count; ++i)
        CHECK(rec->steps[i] == want[i]);
}

static void test_observer_sees_every_step_and_partial_state(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    Recorder rec;
    static const unsigned want[] = {
        YUDI_RCG_PROBE_STEP_ENTER,
        YUDI_RCG_PROBE_STEP_BASELINE,
        YUDI_RCG_PROBE_STEP_GMU_ROOT,
        YUDI_RCG_PROBE_STEP_GMU_CFG,
        YUDI_RCG_PROBE_STEP_GMU_PROGRAMMED,
        YUDI_RCG_PROBE_STEP_GMU_MEASURED,
        YUDI_RCG_PROBE_STEP_XO_ROOT,
        YUDI_RCG_PROBE_STEP_XO_CFG,
        YUDI_RCG_PROBE_STEP_XO_PROGRAMMED,
        YUDI_RCG_PROBE_STEP_XO_MEASURED,
        YUDI_RCG_PROBE_STEP_BEFORE_RESTORE,
        YUDI_RCG_PROBE_STEP_RESTORED,
    };
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));

    CHECK(yudi_gpu_rcg_probe_run_observed(&io, fake_measure, &c,
                                          record_step, &rec, &r) ==
          YUDI_RCG_PROBE_OK);
    check_sequence(&rec, want, sizeof(want) / sizeof(want[0]));
    CHECK(rec.partial[4].gmu.cfg_programmed == r.gmu.cfg_programmed);
    CHECK(rec.partial[4].gmu.cfg_programmed != 0u);
    CHECK(rec.partial[11].restored == 1);
}

static void test_observer_stops_at_gmu_root_timeout(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    Recorder rec;
    static const unsigned want[] = {
        YUDI_RCG_PROBE_STEP_ENTER,
        YUDI_RCG_PROBE_STEP_BASELINE,
        YUDI_RCG_PROBE_STEP_GMU_ROOT,
        YUDI_RCG_PROBE_STEP_BEFORE_RESTORE,
        YUDI_RCG_PROBE_STEP_RESTORED,
    };
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));
    f.root_off_stuck = 1;
    f.regs[GMU_CMD] = YUDI_RCG_PROBE_CMD_ROOT_OFF;
    f.regs[XO_CMD] = YUDI_RCG_PROBE_CMD_ROOT_OFF;

    CHECK(yudi_gpu_rcg_probe_run_observed(&io, fake_measure, &c,
                                          record_step, &rec, &r) ==
          YUDI_RCG_PROBE_ROOT_TIMEOUT);
    check_sequence(&rec, want, sizeof(want) / sizeof(want[0]));
}

static void test_observer_sees_programmed_before_update_timeout(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    Recorder rec;
    static const unsigned want[] = {
        YUDI_RCG_PROBE_STEP_ENTER,
        YUDI_RCG_PROBE_STEP_BASELINE,
        YUDI_RCG_PROBE_STEP_GMU_ROOT,
        YUDI_RCG_PROBE_STEP_GMU_CFG,
        YUDI_RCG_PROBE_STEP_GMU_PROGRAMMED,
        YUDI_RCG_PROBE_STEP_BEFORE_RESTORE,
        YUDI_RCG_PROBE_STEP_RESTORED,
    };
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));
    f.update_stuck = 1;

    CHECK(yudi_gpu_rcg_probe_run_observed(&io, fake_measure, &c,
                                          record_step, &rec, &r) ==
          YUDI_RCG_PROBE_UPDATE_TIMEOUT);
    check_sequence(&rec, want, sizeof(want) / sizeof(want[0]));
}

static void test_observer_never_runs_on_invalid_input(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiRcgProbeResult r;
    Recorder rec;
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));

    CHECK(yudi_gpu_rcg_probe_run_observed(NULL, fake_measure, &c,
                                          record_step, &rec, &r) ==
          YUDI_RCG_PROBE_INVALID);
    CHECK(yudi_gpu_rcg_probe_run_observed(&io, NULL, &c, record_step, &rec,
                                          &r) == YUDI_RCG_PROBE_INVALID);
    CHECK(yudi_gpu_rcg_probe_run_observed(&io, fake_measure, &c, record_step,
                                          &rec, NULL) ==
          YUDI_RCG_PROBE_INVALID);
    CHECK(rec.count == 0u);
}

static void test_tap_sources_are_measure_table_indices(void)
{
    /* yudi_gpu_measure_run() takes kSources indices, not hardware sel values:
     * cxo=7 (0x1f), cx_gmu=4 (0x1e), gx_gmu=12 (0x12). */
    CHECK(YUDI_RCG_PROBE_SRC_CXO == 7u);
    CHECK(YUDI_RCG_PROBE_SRC_CX_GMU == 4u);
    CHECK(YUDI_RCG_PROBE_SRC_GX_GMU == 12u);
}

int main(void)
{
    test_programs_gmu_and_xo_rows();
    test_update_timeout_still_restores();
    test_root_timeout_still_restores();
    test_restore_mismatch_is_reported();
    test_tap_failure_is_recorded_not_fatal();
    test_ignored_row_keeps_tap_and_reports_restore();
    test_invalid_inputs();
    test_tap_sources_are_measure_table_indices();
    test_observer_sees_every_step_and_partial_state();
    test_observer_stops_at_gmu_root_timeout();
    test_observer_sees_programmed_before_update_timeout();
    test_observer_never_runs_on_invalid_input();
    if (failures) {
        printf("FAIL: yudi gpu rcg probe (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gpu rcg probe\n");
    return 0;
}
