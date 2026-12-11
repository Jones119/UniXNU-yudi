/* Host tests for the GPUCC measurement chain. */
#include "yudi_gpu_measure.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                    \
        }                                                                  \
    } while (0)

#define GCC_WORDS (0x74000u / 4u)

typedef struct {
    uint32_t gpucc[0x10000u / 4u];
    uint32_t gcc[GCC_WORDS];
    struct {
        unsigned window;
        uint32_t offset;
        uint32_t value;
    } writes[256];
    unsigned write_count;
    unsigned reads;
    unsigned delays;
    uint32_t count_short;
    uint32_t count_full;
    int stuck;
    int drop_mux_write;
    int mux_written;
    /* Hardware models: bit31 of a branch CBCR is live CLK_OFF and reads 1
     * whenever bit0 (CBCR_ENA) is clear, so it is never part of the value
     * restored by software. */
    int cbcr_clk_off_model;
    /* GCC debug mux input enable: without GCC CBCR bit0 the GCC side of the
     * debug chain is off and every count is zero. */
    int gcc_debug_enabled;
    /* Model a counter whose MEASURE_CNT is only valid after CNT_EN clears,
     * matching the vendor order (DONE poll, CNT_EN=0, final status read). */
    int count_after_disable;
    uint32_t last_ticks;
} Fake;

typedef struct {
    Fake *f;
    int gcc;
} View;

static uint32_t cbcr_read(const Fake *f, int gcc, uint32_t offset,
                          uint32_t stored)
{
    if (!f->cbcr_clk_off_model)
        return stored;
    int is_cbcr = (!gcc && offset == YUDI_GPU_MEASURE_GPUCC_CBCR) ||
                  (gcc && offset == 0x72008u) ||
                  (gcc && offset == YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR);
    if (!is_cbcr)
        return stored;
    /* CLK_OFF=1 while the branch enable bit is clear. */
    return (stored & 1u) ? (stored & ~0x80000000u) : (stored | 0x80000000u);
}

static uint32_t fake_read(void *ctx, uint32_t offset)
{
    View *v = ctx;
    ++v->f->reads;
    if (!v->gcc && offset == YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX &&
        v->f->drop_mux_write && v->f->mux_written)
        return v->f->gpucc[offset / 4u] | 0x40000000u;
    uint32_t stored = v->gcc ? v->f->gcc[offset / 4u]
                             : v->f->gpucc[offset / 4u];
    return cbcr_read(v->f, v->gcc, offset, stored);
}

static void fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    View *v = ctx;
    Fake *f = v->f;
    CHECK(f->write_count < 256);
    f->writes[f->write_count].window = (unsigned)v->gcc;
    f->writes[f->write_count].offset = offset;
    f->writes[f->write_count].value = value;
    ++f->write_count;
    if (v->gcc) {
        f->gcc[offset / 4u] = value;
        if (offset == 0x72008u)
            f->gcc_debug_enabled = value & 1u;
        if (offset == YUDI_GPU_MEASURE_GCC_MEASURE_CTL) {
            uint32_t ticks = value & YUDI_GPU_MEASURE_TERM_MASK;
            f->last_ticks = ticks;
            if (value & YUDI_GPU_MEASURE_CNT_EN) {
                uint32_t count = ticks == YUDI_GPU_MEASURE_TICKS_SHORT
                                     ? f->count_short
                                     : f->count_full;
                if (!f->gcc_debug_enabled)
                    count = 0;
                f->gcc[YUDI_GPU_MEASURE_GCC_MEASURE_STATUS / 4u] =
                    f->stuck ? 0 : (YUDI_GPU_MEASURE_CNT_DONE | count);
            } else if (f->count_after_disable) {
                /* Count is only readable after CNT_EN clears. */
                uint32_t count = f->last_ticks == YUDI_GPU_MEASURE_TICKS_SHORT
                                     ? f->count_short
                                     : f->count_full;
                if (!f->gcc_debug_enabled)
                    count = 0;
                f->gcc[YUDI_GPU_MEASURE_GCC_MEASURE_STATUS / 4u] =
                    YUDI_GPU_MEASURE_CNT_DONE | count;
            }
        }
    } else {
        if (offset == YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX) {
            f->mux_written = 1;
            if (f->drop_mux_write)
                return;
        }
        f->gpucc[offset / 4u] = value;
    }
}

static void fake_delay(void *ctx, uint32_t us)
{
    View *v = ctx;
    (void)us;
    ++v->f->delays;
}

static void setup(Fake *f, View *gpucc, View *gcc)
{
    memset(f, 0, sizeof(*f));
    f->cbcr_clk_off_model = 1;
    f->gpucc[YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX / 4u] = 0x0u;
    f->gpucc[YUDI_GPU_MEASURE_GPUCC_POSTDIV / 4u] = 0x1u;
    f->gpucc[YUDI_GPU_MEASURE_GPUCC_CBCR / 4u] = 0x80000000u;
    f->gcc[YUDI_GPU_MEASURE_GCC_DEBUG_MUX / 4u] = 0x14bu;
    f->gcc[0x72004u / 4u] = 0x0u;
    f->gcc[0x72008u / 4u] = 0x80000000u;
    f->gcc[YUDI_GPU_MEASURE_GCC_MEASURE_CTL / 4u] = 0x0u;
    f->gcc[YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR / 4u] = 0x80000000u;
    f->gcc_debug_enabled = 0;
    f->count_short = 4000u;
    f->count_full = 128000u;
    gpucc->f = f;
    gpucc->gcc = 0;
    gcc->f = f;
    gcc->gcc = 1;
}

static YudiMmio io_of(View *v)
{
    YudiMmio io;
    io.read = fake_read;
    io.write = fake_write;
    io.udelay = fake_delay;
    io.ctx = v;
    return io;
}

static void test_source_table(void)
{
    uint32_t sel = 0;

    CHECK(yudi_gpu_measure_source_count() == 23u);
    CHECK(strcmp(yudi_gpu_measure_source_name(0), "ahb") == 0);
    CHECK(yudi_gpu_measure_source_sel(0, &sel) == YUDI_GPU_MEASURE_OK);
    CHECK(sel == 0x16u);
    CHECK(strcmp(yudi_gpu_measure_source_name(12), "gx_gmu") == 0);
    CHECK(yudi_gpu_measure_source_sel(12, &sel) == YUDI_GPU_MEASURE_OK);
    CHECK(sel == 0x12u);
    CHECK(strcmp(yudi_gpu_measure_source_name(7), "cxo") == 0);
    CHECK(yudi_gpu_measure_source_sel(7, &sel) == YUDI_GPU_MEASURE_OK);
    CHECK(sel == 0x1fu);
    CHECK(strcmp(yudi_gpu_measure_source_name(22), "measure_only_gx_gfx3d") == 0);
    CHECK(yudi_gpu_measure_source_sel(22, &sel) == YUDI_GPU_MEASURE_OK);
    CHECK(sel == 0x0eu);
    CHECK(yudi_gpu_measure_source_name(23) == NULL);
    CHECK(yudi_gpu_measure_source_sel(23, &sel) == YUDI_GPU_MEASURE_INVALID);
    CHECK(yudi_gpu_measure_source_sel(0, NULL) == YUDI_GPU_MEASURE_INVALID);
}

static void test_run_writes_and_restores(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 0, &r) == YUDI_GPU_MEASURE_OK);
    CHECK(r.source == 0u);
    CHECK(r.source_sel == 0x16u);
    CHECK(r.raw_short == 4000u);
    CHECK(r.raw_full == 128000u);
    CHECK(r.clock_off == 0);
    CHECK(r.no_edges == 0);
    CHECK(r.restored == 1);
    /* Counter rate ~4.6875 MHz, then GCC_POSTDIV=2 and GPUCC_POSTDIV=2. */
    CHECK(r.rate_hz > 18000000ull && r.rate_hz < 20000000ull);

    /* configured writes come first, in the documented order */
    CHECK(f.writes[0].window == 0u);
    CHECK(f.writes[0].offset == YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX);
    CHECK(f.writes[0].value == 0x16u);
    CHECK(f.writes[1].offset == YUDI_GPU_MEASURE_GPUCC_POSTDIV);
    CHECK(f.writes[1].value == 0x1u); /* (post_div_val - 1) << shift */
    CHECK(f.writes[2].offset == YUDI_GPU_MEASURE_GPUCC_CBCR);
    CHECK((f.writes[2].value & 1u) == 1u);
    CHECK(f.writes[3].window == 1u);
    CHECK(f.writes[3].offset == YUDI_GPU_MEASURE_GCC_DEBUG_MUX);
    CHECK(f.writes[3].value == 0x16eu);
    CHECK(f.writes[4].offset == YUDI_GPU_MEASURE_GCC_POSTDIV);
    CHECK(f.writes[4].value == 0x1u); /* (post_div_val - 1) << shift */
    CHECK(f.writes[5].offset == YUDI_GPU_MEASURE_GCC_DEBUG_CBCR);
    CHECK((f.writes[5].value & 1u) == 1u);
    CHECK(f.writes[6].offset == YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR);
    CHECK((f.writes[6].value & 1u) == 1u);

    /* every saved register is restored to its original writable state */
    CHECK(f.gpucc[YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX / 4u] == 0x0u);
    CHECK(f.gpucc[YUDI_GPU_MEASURE_GPUCC_POSTDIV / 4u] == 0x1u);
    CHECK((f.gpucc[YUDI_GPU_MEASURE_GPUCC_CBCR / 4u] & 1u) == 0u);
    CHECK(f.gcc[YUDI_GPU_MEASURE_GCC_DEBUG_MUX / 4u] == 0x14bu);
    CHECK(f.gcc[YUDI_GPU_MEASURE_GCC_POSTDIV / 4u] == 0x0u);
    CHECK((f.gcc[YUDI_GPU_MEASURE_GCC_DEBUG_CBCR / 4u] & 1u) == 0u);
    CHECK(f.gcc[YUDI_GPU_MEASURE_GCC_MEASURE_CTL / 4u] == 0x0u);
    CHECK((f.gcc[YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR / 4u] & 1u) == 0u);

    /* the last eight writes are exactly the restore sequence */
    CHECK(f.write_count >= 8u);
    unsigned first = f.write_count - 8u;
    CHECK(f.writes[first].offset == YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX);
    CHECK(f.writes[first + 7].offset == YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR);
}

static void test_clock_off_detection(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    f.count_short = 777u;
    f.count_full = 777u;
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 12, &r) == YUDI_GPU_MEASURE_OK);
    CHECK(r.clock_off == 1);
    CHECK(r.rate_hz == 0u);
    CHECK(r.restored == 1);
    CHECK(f.gpucc[YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX / 4u] == 0x0u);
}

static void test_timeout_still_restores(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    f.stuck = 1;
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 0, &r) ==
           YUDI_GPU_MEASURE_TIMEOUT);
    CHECK(r.restored == 1);
    CHECK(r.polls_short == 0u);
    CHECK((f.gcc[YUDI_GPU_MEASURE_GCC_MEASURE_CTL / 4u] &
            YUDI_GPU_MEASURE_CNT_EN) == 0u);
    CHECK((f.gpucc[YUDI_GPU_MEASURE_GPUCC_CBCR / 4u] & 1u) == 0u);
    CHECK(f.gcc[YUDI_GPU_MEASURE_GCC_DEBUG_MUX / 4u] == 0x14bu);
}

static void test_invalid_inputs(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(NULL, &gcc_io, 0, &r) ==
           YUDI_GPU_MEASURE_INVALID);
    CHECK(yudi_gpu_measure_run(&gpu_io, NULL, 0, &r) ==
           YUDI_GPU_MEASURE_INVALID);
    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 0, NULL) ==
           YUDI_GPU_MEASURE_INVALID);
    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 23, &r) ==
           YUDI_GPU_MEASURE_INVALID);

    YudiMmio no_write = gpu_io;
    no_write.write = NULL;
    CHECK(yudi_gpu_measure_run(&no_write, &gcc_io, 0, &r) ==
           YUDI_GPU_MEASURE_INVALID);
    CHECK(f.write_count == 0u);
}

static void test_rate_matches_reference_formula(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    f.count_short = 1000u;
    f.count_full = 262144u;
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 7, &r) == YUDI_GPU_MEASURE_OK);
    uint64_t expect = ((((uint64_t)262144u * 10ull) + 15ull) * 4800000ull) /
                      ((0x20000ull * 10ull) + 35ull);
    expect *= 4ull; /* GCC and GPUCC post_div_val both equal 2. */
    CHECK(r.rate_hz == expect);
}

static void test_no_edges_is_distinct_from_clock_off(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    f.count_short = 0;
    f.count_full = 0;
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    /* 0/0 with DONE is the stage10 hardware signature: the counter ran but
     * no edge reached it. It must not be labelled "clock off" (which needs
     * equal nonzero counts after a successful measurement). */
    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 7, &r) == YUDI_GPU_MEASURE_OK);
    CHECK(r.no_edges == 1);
    CHECK(r.clock_off == 0);
    CHECK(r.rate_hz == 0u);
    CHECK(r.restored == 1);
}

static void test_count_is_read_after_cnt_disable(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    f.count_after_disable = 1;
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 0, &r) == YUDI_GPU_MEASURE_OK);
    CHECK(r.raw_short == 4000u);
    CHECK(r.raw_full == 128000u);
    CHECK(r.rate_hz > 18000000ull && r.rate_hz < 20000000ull);
}

static void test_nonzero_cbcr_status_is_not_restored(void)
{
    /* A saved CLK_OFF bit31 reads as 1; restoring it must not be compared
     * literally. Only bit0 is software-writable on these CBCRs. */
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 0, &r) == YUDI_GPU_MEASURE_OK);
    CHECK(r.saved_cbcr == 0x80000000u);
    CHECK(r.saved_gcc_debug_cbcr == 0x80000000u);
    CHECK(r.saved_xo_div4_cbcr == 0x80000000u);
    CHECK(r.restored == 1);
}

static void test_restore_mismatch_is_reported(void)
{
    Fake f;
    View gpucc, gcc;
    setup(&f, &gpucc, &gcc);
    f.drop_mux_write = 1;
    YudiMmio gpu_io = io_of(&gpucc);
    YudiMmio gcc_io = io_of(&gcc);
    YudiGpuMeasureResult r;

    CHECK(yudi_gpu_measure_run(&gpu_io, &gcc_io, 0, &r) ==
           YUDI_GPU_MEASURE_RESTORE);
    CHECK(r.restored == 0);
}

int main(void)
{
    test_source_table();
    test_run_writes_and_restores();
    test_clock_off_detection();
    test_timeout_still_restores();
    test_invalid_inputs();
    test_restore_mismatch_is_reported();
    test_rate_matches_reference_formula();
    test_no_edges_is_distinct_from_clock_off();
    test_count_is_read_after_cnt_disable();
    test_nonzero_cbcr_status_is_not_restored();
    if (failures) {
        printf("FAIL: yudi gpu measure (%d checks)\n", failures);
        return 1;
    }
    puts("PASS: yudi gpu measure");
    return 0;
}
