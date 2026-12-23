/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_hub_ahb.h"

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

#define CMD_OFF 0x93ecu
#define CFG_OFF 0x93f0u
#define DIV_OFF 0x9430u
#define AHB_OFF 0x911cu

typedef struct {
    uint32_t cmd;
    uint32_t cfg;
    uint32_t div;
    uint32_t ahb;
    int rcg_takes;        /* configure moves the divider/tap */
    int update_stuck;     /* UPDATE never self-clears */
    int root_off_stuck;   /* ROOT_OFF never clears */
    int ahb_gated;        /* hardware refuses bit0 while the parent is off */
    int cfg_write_ignored;
    unsigned writes;
    uint32_t last_cmd_write;
    uint32_t last_ahb_write;
    int measured;         /* callback count */
    uint64_t rates[4];
} Fake;

typedef struct {
    Fake *f;
} Ctx;

static int parent_configured(const Fake *f)
{
    return f->rcg_takes && (f->cfg & YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL) &&
           ((f->cfg >> YUDI_HUB_AHB_RCG_CFG_SRC_SEL_SHIFT) & 7u) ==
               YUDI_HUB_AHB_RCG_SRC_GPLL0_DIV;
}

static uint32_t rd_reg(Fake *f, uint32_t off)
{
    switch (off) {
    case CMD_OFF:
        return f->cmd;
    case CFG_OFF:
        return f->cfg;
    case DIV_OFF:
        return f->div;
    case AHB_OFF:
        return (f->ahb_gated && !parent_configured(f)) ? (f->ahb & ~1u)
                                                      : f->ahb;
    default:
        return 0;
    }
}

static uint32_t fake_read(void *ctx, uint32_t off)
{
    return rd_reg(((Ctx *)ctx)->f, off);
}

static void fake_write(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = ((Ctx *)ctx)->f;
    ++f->writes;
    if (off == CMD_OFF) {
        f->last_cmd_write = value;
        f->cmd = value;
        if (value & YUDI_HUB_AHB_RCG_CMD_UPDATE) {
            if (!f->update_stuck)
                f->cmd &= ~YUDI_HUB_AHB_RCG_CMD_UPDATE;
            if (f->rcg_takes && (f->cfg & YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL) &&
                ((f->cfg >> YUDI_HUB_AHB_RCG_CFG_SRC_SEL_SHIFT) & 7u) ==
                    YUDI_HUB_AHB_RCG_SRC_GPLL0_DIV)
                f->div = 4u;
        }
        if (value & YUDI_HUB_AHB_RCG_CMD_ROOT_EN) {
            if (!f->root_off_stuck)
                f->cmd &= ~YUDI_HUB_AHB_RCG_CMD_ROOT_OFF;
        }
        return;
    }
    if (off == CFG_OFF) {
        /* cfg_write_ignored models a register field that refuses to take the
         * restored value (bit21 stays set), so the restore verdict must fail. */
        f->cfg = f->cfg_write_ignored ? (value | (1u << 21)) : value;
        return;
    }
    if (off == AHB_OFF) {
        f->last_ahb_write = value;
        f->ahb = value; /* refusal is modelled on readback, not on the write */
        return;
    }
}

static void fake_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

/* Tap model: the ahb debug tap follows the hub RCG source selection. */
static int fake_measure(void *ctx, unsigned source, uint64_t *hz)
{
    Fake *f = ((Ctx *)ctx)->f;
    ++f->measured;
    if (source != YUDI_HUB_AHB_SOURCE_AHB)
        return -1;
    *hz = parent_configured(f) ? 150000000ull : 19200000ull;
    return 0;
}

static void setup(Fake *f, Ctx *c, YudiMmio *io)
{
    memset(f, 0, sizeof(*f));
    f->rcg_takes = 1;
    f->ahb_gated = 1;
    f->div = 0;
    c->f = f;
    io->read = fake_read;
    io->write = fake_write;
    io->udelay = fake_udelay;
    io->ctx = c;
}

static void test_rcg_config_moves_tap_and_branch_holds(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_OK);
    CHECK(r.rate_before_hz == 19200000ull);
    CHECK(r.rate_after_rcg_hz == 150000000ull);
    CHECK(r.div_nonzero_observed == 1);
    CHECK(r.ahb_ours == 1);
    CHECK(r.ahb_held == 1);
    CHECK(r.sample_count == YUDI_HUB_AHB_SAMPLE_COUNT);
    CHECK(r.samples[0] & 1u);
    CHECK(r.div_after_rcg == 4u);
    CHECK(r.restored == 1);
    CHECK(f.ahb == 0u);
    CHECK(f.cfg == 0u);
    CHECK(f.cmd == 0u);

    /* HUB150 uses the vendor F() hardware value 2*2-1 = 3 and source 6. */
    CHECK((r.branch_write_value & 1u) == 1u);
    CHECK(f.writes > 0u);
    CHECK((r.cfg_programmed >> YUDI_HUB_AHB_RCG_CFG_SRC_SEL_SHIFT & 7u) ==
          YUDI_HUB_AHB_RCG_SRC_GPLL0_DIV);
    CHECK((r.cfg_programmed & 0x1fu) == YUDI_HUB_AHB_RCG_PRE_DIV_150M);
    CHECK(r.cfg_programmed & YUDI_HUB_AHB_RCG_CFG_HW_CLK_CTRL);
}

static void test_parent_off_reports_no_hold(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);
    f.rcg_takes = 0;

    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_OK);
    CHECK(r.rate_before_hz == 19200000ull);
    CHECK(r.rate_after_rcg_hz == 19200000ull);
    CHECK(r.div_nonzero_observed == 0);
    CHECK(r.ahb_held == 0);
    CHECK(r.restored == 1);
    CHECK(f.ahb == 0u);
    CHECK(f.cfg == 0u);
}

static void test_update_timeout_still_restores(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);
    f.update_stuck = 1;

    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_UPDATE_TIMEOUT);
    CHECK(r.ahb_write_count == 0u);
    CHECK(r.restored == 1);
    CHECK(f.ahb == 0u);
    CHECK(f.cfg == 0u);
}

static void test_root_off_timeout_still_restores(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);
    f.root_off_stuck = 1;
    f.cmd = YUDI_HUB_AHB_RCG_CMD_ROOT_OFF;

    /* The model never clears ROOT_OFF, so the bounded poll must fail before
     * any branch write and still restore the RCG state. */
    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_ROOT_TIMEOUT);
    CHECK(r.ahb_write_count == 0u);
    CHECK(r.restored == 1);
    CHECK(f.cfg == 0u);
    CHECK(f.ahb == 0u);
}

static void test_already_requested_branch_is_not_ours(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);
    f.ahb = 1u;
    f.ahb_gated = 0;

    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_OK);
    CHECK(r.ahb_ours == 0);
    CHECK(r.ahb_held == 1);
    CHECK(f.ahb == 1u); /* an existing request is never cleared */
}

static void test_restore_mismatch_is_reported(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);
    f.cfg_write_ignored = 1;

    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_RESTORE);
    CHECK(r.restored == 0);
}

typedef struct {
    Fake *f;
    unsigned calls;
    unsigned writes_seen;
    int held_seen;
    unsigned samples_seen;
    int restored_seen;
} Obs;

static void observe_failure_point(void *ctx, const YudiHubAhbResult *partial)
{
    Obs *o = ctx;
    ++o->calls;
    o->writes_seen = o->f->writes;
    o->held_seen = partial->ahb_held;
    o->samples_seen = partial->sample_count;
    o->restored_seen = partial->restored;
}

static void test_observer_runs_at_failure_point(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);
    Obs obs = {.f = &f};

    CHECK(yudi_gpu_hub_ahb_run_observed(&io, fake_measure, &c,
                                        observe_failure_point, &obs,
                                        &r) == YUDI_HUB_AHB_OK);
    /* Exactly once, after the five readbacks, before the restore writes. */
    CHECK(obs.calls == 1u);
    CHECK(obs.samples_seen == YUDI_HUB_AHB_SAMPLE_COUNT);
    CHECK(obs.writes_seen == 5u);
    CHECK(obs.held_seen == 1);
    CHECK(obs.restored_seen == 0);
    CHECK(r.restored == 1);
    CHECK(f.ahb == 0u);
    CHECK(f.cfg == 0u);

    /* The NULL observer wrapper never calls it. */
    Obs unused = {.f = &f};
    setup(&f, &c, &io);
    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_OK);
    CHECK(unused.calls == 0u);
}

static void test_invalid_inputs(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiHubAhbResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_hub_ahb_run(NULL, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_INVALID);
    CHECK(yudi_gpu_hub_ahb_run(&io, NULL, &c, &r) ==
          YUDI_HUB_AHB_INVALID);
    CHECK(yudi_gpu_hub_ahb_run(&io, fake_measure, &c, NULL) ==
          YUDI_HUB_AHB_INVALID);

    YudiMmio no_write = io;
    no_write.write = NULL;
    CHECK(yudi_gpu_hub_ahb_run(&no_write, fake_measure, &c, &r) ==
          YUDI_HUB_AHB_INVALID);
}

int main(void)
{
    test_rcg_config_moves_tap_and_branch_holds();
    test_parent_off_reports_no_hold();
    test_update_timeout_still_restores();
    test_root_off_timeout_still_restores();
    test_already_requested_branch_is_not_ours();
    test_restore_mismatch_is_reported();
    test_observer_runs_at_failure_point();
    test_invalid_inputs();
    if (failures) {
        printf("FAIL: yudi gpu hub ahb (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gpu hub ahb\n");
    return 0;
}
