/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_ahb_variant.h"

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

typedef struct {
    uint32_t reg;
    uint32_t ctx[YUDI_AHB_VARIANT_CONTEXT_COUNT];
    int sticky32;
    int sticky32_after; /* number of leading 32-bit writes that are dropped */
    int ignore_restore;
    int flip_context;

    unsigned writes;
    uint32_t write_offsets[16];
    uint32_t write_values[16];
    unsigned clk_dis_writes;
    unsigned bad_offsets;
} Fake;

typedef struct {
    Fake *f;
} Ctx;

static uint32_t fake_read(void *ctx, uint32_t off)
{
    Fake *f = ((Ctx *)ctx)->f;
    if (off == YUDI_AHB_VARIANT_REG)
        return f->reg;
    switch (off) {
    case 0x9120u:
        return f->ctx[0];
    case 0x912cu:
        return f->ctx[1];
    case 0x9148u:
        return f->ctx[2];
    case 0x93e8u:
        return f->ctx[3];
    case 0x9108u:
        return f->ctx[4];
    case 0x910cu:
        return f->ctx[5];
    default:
        return 0xffffffffu;
    }
}

static void fake_write(void *ctx, uint32_t off, uint32_t value)
{
    Fake *f = ((Ctx *)ctx)->f;

    if (off != YUDI_AHB_VARIANT_REG)
        ++f->bad_offsets;
    if (f->writes < 16) {
        f->write_offsets[f->writes] = off;
        f->write_values[f->writes] = value;
    }
    ++f->writes;
    if (value & YUDI_AHB_VARIANT_CLK_DIS)
        ++f->clk_dis_writes;
    if (f->flip_context && !(value & YUDI_AHB_VARIANT_ENABLE))
        f->ctx[0] ^= 0x80000000u;
    if (off != YUDI_AHB_VARIANT_REG)
        return;
    if (f->ignore_restore && !(value & YUDI_AHB_VARIANT_ENABLE)) {
        f->reg |= YUDI_AHB_VARIANT_ENABLE;
        return;
    }
    /* A plain restore write (bit0 clear) is always accepted; "not sticky"
     * only models a refused enable bit. */
    if (!(value & YUDI_AHB_VARIANT_ENABLE)) {
        f->reg = value;
        return;
    }
    if (f->sticky32_after > 0) {
        --f->sticky32_after;
        return;
    }
    if (!f->sticky32)
        return;
    f->reg = value;
}

static void fake_udelay(void *ctx, uint32_t us)
{
    (void)ctx;
    (void)us;
}

static void setup(Fake *f, Ctx *c, YudiMmio *io)
{
    memset(f, 0, sizeof(*f));
    for (unsigned i = 0; i < YUDI_AHB_VARIANT_CONTEXT_COUNT; ++i)
        f->ctx[i] = 0x100u + i;
    c->f = f;
    io->read = fake_read;
    io->write = fake_write;
    io->udelay = fake_udelay;
    io->ctx = c;
}

static void test_repeat_refused_and_restored(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_ahb_variant_run(&io, &r) == YUDI_AHB_VARIANT_OK);
    CHECK(r.raw == 0u);
    CHECK(r.already_set == 0);
    CHECK(r.force_off == 0);
    CHECK(r.repeat_stuck == 0);
    CHECK(r.first_after_write == 0u);
    CHECK(r.sample_count == YUDI_AHB_VARIANT_SAMPLE_COUNT);
    CHECK(r.sample_us[5] == 1000u);
    CHECK(r.context_changed == 0);
    CHECK(r.restored == 1);
    CHECK(r.after_restore == 0u);
    CHECK(f.reg == 0u);
    CHECK(f.bad_offsets == 0u);
    CHECK(f.clk_dis_writes == 0u);
    /* write_count counts 32-bit writes: two repeat plus one restore. */
    CHECK(r.write_count == 3u);
    for (unsigned i = 0; i < f.writes; ++i) {
        CHECK(f.write_offsets[i] == YUDI_AHB_VARIANT_REG);
        CHECK(f.write_values[i] == 0u || f.write_values[i] == 1u);
    }
}

static void test_repeat_second_write_sticks(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);
    f.sticky32 = 1;
    f.sticky32_after = 1; /* the first 32-bit write is dropped */

    CHECK(yudi_gpu_ahb_variant_run(&io, &r) == YUDI_AHB_VARIANT_OK);
    CHECK(r.first_after_write == 0u);
    CHECK(r.repeat_stuck == 1);
    CHECK(r.samples[0] == 1u);
    CHECK(r.restored == 1);
}

static void test_already_set_is_observed_only(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);
    f.reg = YUDI_AHB_VARIANT_ENABLE;

    CHECK(yudi_gpu_ahb_variant_run(&io, &r) == YUDI_AHB_VARIANT_OK);
    CHECK(r.already_set == 1);
    CHECK(r.repeat_stuck == 1);
    CHECK(r.sample_count == 0u);
    CHECK(f.writes == 0u);
}

static void test_force_off_is_observed_only(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);
    f.reg = YUDI_AHB_VARIANT_CLK_DIS;

    CHECK(yudi_gpu_ahb_variant_run(&io, &r) == YUDI_AHB_VARIANT_OK);
    CHECK(r.force_off == 1);
    CHECK(r.restored == 1);
    CHECK(f.writes == 0u);
}

static void test_restore_mismatch_is_reported(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);
    f.ignore_restore = 1;

    CHECK(yudi_gpu_ahb_variant_run(&io, &r) == YUDI_AHB_VARIANT_RESTORE);
    CHECK(r.restored == 0);
    CHECK((r.after_restore & 1u) == 1u);
}

static void test_context_change_is_counted(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);
    f.flip_context = 1;

    CHECK(yudi_gpu_ahb_variant_run(&io, &r) == YUDI_AHB_VARIANT_OK);
    CHECK(r.context_changed == 1);
    CHECK(r.restored == 1);
}

static void test_invalid_inputs(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    setup(&f, &c, &io);

    CHECK(yudi_gpu_ahb_variant_run(NULL, &r) == YUDI_AHB_VARIANT_INVALID);
    CHECK(yudi_gpu_ahb_variant_run(&io, NULL) == YUDI_AHB_VARIANT_INVALID);

    YudiMmio no_read = io;
    no_read.read = NULL;
    CHECK(yudi_gpu_ahb_variant_run(&no_read, &r) ==
          YUDI_AHB_VARIANT_INVALID);
    YudiMmio no_write = io;
    no_write.write = NULL;
    CHECK(yudi_gpu_ahb_variant_run(&no_write, &r) ==
          YUDI_AHB_VARIANT_INVALID);
}

typedef struct {
    unsigned count;
    unsigned steps[16];
    YudiAhbVariantResult partial[16];
} Recorder;

static void record_step(void *ctx, unsigned step,
                        const YudiAhbVariantResult *partial)
{
    Recorder *rec = (Recorder *)ctx;

    if (rec->count < 16) {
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

static void test_observer_sees_32bit_repeat_only(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    Recorder rec;
    static const unsigned want[] = {
        YUDI_AHB_VARIANT_STEP_ENTER,
        YUDI_AHB_VARIANT_STEP_BASELINE,
        YUDI_AHB_VARIANT_STEP_REPEAT_BEFORE,
        YUDI_AHB_VARIANT_STEP_REPEAT_AFTER,
        YUDI_AHB_VARIANT_STEP_RESTORED,
    };
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));

    CHECK(yudi_gpu_ahb_variant_run_observed(&io, record_step, &rec, &r) ==
          YUDI_AHB_VARIANT_OK);
    check_sequence(&rec, want, sizeof(want) / sizeof(want[0]));
    CHECK(rec.partial[3].sample_count == YUDI_AHB_VARIANT_SAMPLE_COUNT);
    CHECK(rec.partial[3].write_count == 3u);
    CHECK(rec.partial[4].restored == 1);
}

static void test_observer_reports_observed_only_baseline(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    Recorder rec;
    static const unsigned want[] = {
        YUDI_AHB_VARIANT_STEP_ENTER,
        YUDI_AHB_VARIANT_STEP_BASELINE,
        YUDI_AHB_VARIANT_STEP_RESTORED,
    };
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));
    f.reg = YUDI_AHB_VARIANT_ENABLE;

    CHECK(yudi_gpu_ahb_variant_run_observed(&io, record_step, &rec, &r) ==
          YUDI_AHB_VARIANT_OK);
    check_sequence(&rec, want, sizeof(want) / sizeof(want[0]));
    CHECK(f.writes == 0u);
    CHECK(rec.partial[2].restored == 1);
}

static void test_observer_sees_restore_mismatch(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    Recorder rec;
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));
    f.ignore_restore = 1;

    CHECK(yudi_gpu_ahb_variant_run_observed(&io, record_step, &rec, &r) ==
          YUDI_AHB_VARIANT_RESTORE);
    CHECK(rec.count == 5u);
    CHECK(rec.steps[4] == YUDI_AHB_VARIANT_STEP_RESTORED);
    CHECK(rec.partial[4].restored == 0);
}

static void test_observer_never_runs_on_invalid_input(void)
{
    Fake f;
    Ctx c;
    YudiMmio io;
    YudiAhbVariantResult r;
    Recorder rec;
    setup(&f, &c, &io);
    memset(&rec, 0, sizeof(rec));

    CHECK(yudi_gpu_ahb_variant_run_observed(NULL, record_step, &rec, &r) ==
          YUDI_AHB_VARIANT_INVALID);
    CHECK(yudi_gpu_ahb_variant_run_observed(&io, record_step, &rec, NULL) ==
          YUDI_AHB_VARIANT_INVALID);
    CHECK(rec.count == 0u);
}

int main(void)
{
    test_repeat_refused_and_restored();
    test_repeat_second_write_sticks();
    test_already_set_is_observed_only();
    test_force_off_is_observed_only();
    test_restore_mismatch_is_reported();
    test_context_change_is_counted();
    test_invalid_inputs();
    test_observer_sees_32bit_repeat_only();
    test_observer_reports_observed_only_baseline();
    test_observer_sees_restore_mismatch();
    test_observer_never_runs_on_invalid_input();
    if (failures) {
        printf("FAIL: yudi gpu ahb variant (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gpu ahb variant\n");
    return 0;
}
