/* Host tests for the fixed read-only GMU/GBIF accessibility snapshot. */
#include "yudi_gpu_access.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t gpu[0x40000 / 4];
    uint32_t gmu[0x37000 / 4];
    unsigned reads;
    uint32_t last_offset;
} Fake;

static uint32_t *regs_for(Fake *f, unsigned role)
{
    return role == YUDI_GPU_WINDOW_GPU ? f->gpu : f->gmu;
}

static uint32_t fake_read(void *ctx, uint32_t offset)
{
    Fake *f = ctx;
    ++f->reads;
    f->last_offset = offset;
    return 0;
}

/* Separate read callback records the role by using distinct contexts. */
typedef struct { Fake *fake; unsigned role; } RoleCtx;
static uint32_t role_read(void *ctx, uint32_t offset)
{
    RoleCtx *r = ctx;
    uint32_t value = 0x1000u + r->role;
    (void)fake_read(r->fake, offset);
    regs_for(r->fake, r->role)[offset / 4] = value;
    return value;
}

static YudiMmio io(RoleCtx *ctx, Fake *f, unsigned role)
{
    YudiMmio m;
    memset(&m, 0, sizeof(m));
    ctx->fake = f; ctx->role = role;
    m.read = role_read;
    m.write = NULL;
    m.udelay = NULL;
    m.ctx = ctx;
    return m;
}

static void test_five_reads_and_physical_addresses(void)
{
    Fake f;
    RoleCtx gc, mc;
    memset(&f, 0, sizeof(f));
    YudiMmio gpu = io(&gc, &f, YUDI_GPU_WINDOW_GPU);
    YudiMmio gmu = io(&mc, &f, YUDI_GPU_WINDOW_GMU);
    YudiGpuAccessRead r;

    static const struct { unsigned role; uint32_t word; uint64_t physical; } expected[] = {
        {YUDI_GPU_WINDOW_GMU, 0x1f800, 0x03d7e000ull},
        {YUDI_GPU_WINDOW_GMU, 0x1f81c, 0x03d7e070ull},
        {YUDI_GPU_WINDOW_GMU, 0x1f980, 0x03d7e600ull},
        {YUDI_GPU_WINDOW_GPU, 0x3c45, 0x03d0f114ull},
        {YUDI_GPU_WINDOW_GPU, 0x3c46, 0x03d0f118ull},
    };
    for (unsigned i = 0; i < YUDI_GPU_ACCESS_READ_COUNT; ++i) {
        memset(&r, 0, sizeof(r));
        assert(yudi_gpu_access_read(i, &gpu, &gmu, &r) == 0);
        assert(r.role == expected[i].role);
        assert(r.word == expected[i].word);
        assert(r.physical == expected[i].physical);
        assert(r.offset == (uint32_t)(r.physical -
            (r.role == YUDI_GPU_WINDOW_GMU ? 0x03d68000ull : 0x03d00000ull)));
        assert(r.value == 0x1000u + r.role);
    }
    assert(f.reads == 5);
}

static void test_bad_arguments_are_rejected_before_mmio(void)
{
    Fake f;
    RoleCtx gc, mc;
    memset(&f, 0, sizeof(f));
    YudiMmio gpu = io(&gc, &f, YUDI_GPU_WINDOW_GPU);
    YudiMmio gmu = io(&mc, &f, YUDI_GPU_WINDOW_GMU);
    YudiGpuAccessRead r;

    assert(yudi_gpu_access_read(YUDI_GPU_ACCESS_READ_COUNT, &gpu, &gmu, &r) == -1);
    assert(yudi_gpu_access_read(0, NULL, &gmu, &r) == -1);
    assert(yudi_gpu_access_read(0, &gpu, NULL, &r) == -1);
    assert(yudi_gpu_access_read(0, &gpu, &gmu, NULL) == -1);
    assert(f.reads == 0);
}

typedef struct {
    uint32_t cc[0xa000 / 4];
    uint32_t gcc[0x1f4200 / 4];
} PrereqValues;

static uint32_t prereq_read(void *ctx, uint32_t offset)
{
    return ((uint32_t *)ctx)[offset / 4];
}

static void test_prerequisite_screen_does_not_require_ahb(void)
{
    PrereqValues v;
    memset(&v, 0, sizeof(v));
    YudiMmio cc = {prereq_read, NULL, NULL, v.cc};
    YudiMmio gcc = {prereq_read, NULL, NULL, v.gcc};
    uint32_t missing = 0;

    v.cc[0x913c / 4] = v.cc[0x9144 / 4] = 1;
    v.cc[0x9148 / 4] = v.cc[0x93e8 / 4] = 1;
    v.gcc[0x81154 / 4] = v.gcc[0x81010 / 4] = 1;
    v.gcc[0x81018 / 4] = 1;
    /* AHB deliberately zero: it is not part of this screen. */
    v.cc[0x911c / 4] = 0;

    assert(yudi_gpu_access_prerequisites(&cc, &gcc, &missing) == 0);
    assert(missing == 0);
    v.gcc[0x81010 / 4] = 0x80000001u; /* request set but CLK_OFF */
    assert(yudi_gpu_access_prerequisites(&cc, &gcc, &missing) == 0);
    assert(missing == YUDI_GPU_ACCESS_MISSING_MEMNOC);
    v.gcc[0x81010 / 4] = 1;
    v.cc[0x9148 / 4] = 0;
    assert(yudi_gpu_access_prerequisites(&cc, &gcc, &missing) == 0);
    assert(missing == YUDI_GPU_ACCESS_MISSING_HUB_CX);
    assert(yudi_gpu_access_prerequisites(NULL, &gcc, &missing) == -1);
    assert(yudi_gpu_access_prerequisites(&cc, NULL, &missing) == -1);
    assert(yudi_gpu_access_prerequisites(&cc, &gcc, NULL) == -1);
}

static void test_page_bias_translation_and_bounds(void)
{
    uint32_t local = 0xdeadbeef;

    assert(yudi_gpu_access_page_offset(0xf114, 0xf000, &local) == 0);
    assert(local == 0x114);
    assert(yudi_gpu_access_page_offset(0xf118, 0xf000, &local) == 0);
    assert(local == 0x118);
    assert(yudi_gpu_access_page_offset(0x16000, 0x16000, &local) == 0);
    assert(local == 0);
    assert(yudi_gpu_access_page_offset(0x16070, 0x16000, &local) == 0);
    assert(local == 0x70);
    assert(yudi_gpu_access_page_offset(0x16600, 0x16000, &local) == 0);
    assert(local == 0x600);

    assert(yudi_gpu_access_page_offset(0xefff, 0xf000, &local) == -1);
    assert(yudi_gpu_access_page_offset(0x10000, 0xf000, &local) == -1);
    assert(yudi_gpu_access_page_offset(0x17000, 0x16000, &local) == -1);
    assert(yudi_gpu_access_page_offset(0x16000, 0x16000, NULL) == -1);
}

typedef struct {
    uint32_t halt;
    uint32_t ack;
    uint32_t reads;
    uint32_t delays[6];
    unsigned delay_count;
    unsigned writes;
} TraceFake;

static uint32_t trace_read(void *ctx, uint32_t offset)
{
    TraceFake *f = ctx;
    ++f->reads;
    if (offset == 0xf114) return f->halt;
    assert(offset == 0xf118);
    return f->ack;
}

static void trace_delay(void *ctx, uint32_t us)
{
    TraceFake *f = ctx;
    assert(f->delay_count < 6);
    f->delays[f->delay_count++] = us;
}

static void trace_write(void *ctx, uint32_t offset, uint32_t value)
{
    TraceFake *f = ctx;
    (void)offset; (void)value;
    ++f->writes;
}

static void test_gbif_trace_samples_seven_times_without_writes(void)
{
    TraceFake f = {8, 3, 0, {0}, 0, 0};
    YudiMmio gpu = {trace_read, trace_write, trace_delay, &f};
    YudiGbifTrace trace;

    assert(yudi_gpu_gbif_trace(&gpu, &trace) == 0);
    assert(trace.sample_count == 7);
    assert(f.reads == 14 && f.delay_count == 6 && f.writes == 0);
    static const uint32_t times[7] = {0, 10, 100, 1000, 10000, 50000, 100000};
    static const uint32_t delays[6] = {10, 90, 900, 9000, 40000, 50000};
    for (unsigned i = 0; i < 7; ++i) {
        assert(trace.sample_us[i] == times[i]);
        assert(trace.samples[i].halt == 8);
        assert(trace.samples[i].ack == 3);
        if (i < 6) assert(f.delays[i] == delays[i]);
    }

    f.halt = 0;
    f.ack = 0;
    f.reads = 0;
    f.delay_count = 0;
    f.writes = 0;
    assert(yudi_gpu_gbif_trace(&gpu, &trace) == 0);
    assert(trace.samples[6].halt == 0 && trace.samples[6].ack == 0);
    trace.sample_count = 7;
    assert(yudi_gpu_gbif_trace(NULL, &trace) == -1);
    assert(trace.sample_count == 0);
    trace.sample_count = 7;
    assert(yudi_gpu_gbif_trace(&gpu, NULL) == -1);
}

typedef struct {
    unsigned reads[2];
    unsigned writes[2];
} RouteFake;

typedef struct {
    RouteFake *fake;
    unsigned window;
} RouteCtx;

static uint32_t route_read(void *ctx, uint32_t offset)
{
    RouteCtx *c = ctx;
    ++c->fake->reads[c->window];
    return 0x2000u + (c->window << 12) + offset / 4;
}

static void route_write(void *ctx, uint32_t offset, uint32_t value)
{
    RouteCtx *c = ctx;
    (void)offset; (void)value;
    ++c->fake->writes[c->window];
}

static YudiMmio route_io(RouteCtx *c, RouteFake *f, unsigned window)
{
    YudiMmio m;
    memset(&m, 0, sizeof(m));
    c->fake = f;
    c->window = window;
    m.read = route_read;
    m.write = route_write;
    m.ctx = c;
    return m;
}

static void test_route_table_is_fixed_and_read_only(void)
{
    static const struct {
        unsigned window;
        const char *name;
        uint32_t offset;
    } expected[] = {
        {YUDI_GPU_ROUTE_GPUCC, "gpu_debug_mux", 0x9564},
        {YUDI_GPU_ROUTE_GPUCC, "gpu_debug_postdiv", 0x9270},
        {YUDI_GPU_ROUTE_GPUCC, "gpu_debug_cbcr", 0x9274},
        {YUDI_GPU_ROUTE_GPUCC, "ahb", 0x911c},
        {YUDI_GPU_ROUTE_GPUCC, "crc_ahb", 0x9120},
        {YUDI_GPU_ROUTE_GPUCC, "cx_apb", 0x912c},
        {YUDI_GPU_ROUTE_GPUCC, "hub_ahb_div", 0x9430},
        {YUDI_GPU_ROUTE_GPUCC, "hub_rcg_cmd", 0x93ec},
        {YUDI_GPU_ROUTE_GPUCC, "hub_rcg_cfg", 0x93f0},
        {YUDI_GPU_ROUTE_GPUCC, "cx_gdscr", 0x9108},
        {YUDI_GPU_ROUTE_GPUCC, "cx_hw_ctrl", 0x953c},
        {YUDI_GPU_ROUTE_GPUCC, "gmu_rcg_cmd", 0x9318},
        {YUDI_GPU_ROUTE_GPUCC, "gmu_rcg_cfg", 0x931c},
        {YUDI_GPU_ROUTE_GPUCC, "xo_rcg_cmd", 0x9010},
        {YUDI_GPU_ROUTE_GPUCC, "xo_rcg_cfg", 0x9014},
        {YUDI_GPU_ROUTE_GCC, "gcc_debug_mux", 0x72000},
        {YUDI_GPU_ROUTE_GCC, "gcc_debug_postdiv", 0x72004},
        {YUDI_GPU_ROUTE_GCC, "gcc_debug_cbcr", 0x72008},
        {YUDI_GPU_ROUTE_GCC, "gcc_xo_div4_cbcr", 0x7200c},
        {YUDI_GPU_ROUTE_GCC, "gcc_measure_ctl", 0x72038},
        {YUDI_GPU_ROUTE_GCC, "gcc_measure_status", 0x7203c},
        {YUDI_GPU_ROUTE_GCC, "gpu_gpll0_branches", 0x62000},
        {YUDI_GPU_ROUTE_GCC, "gpll0_vote", 0x62018},
        {YUDI_GPU_ROUTE_GCC, "gpu_cfg_ahb", 0x81004},
        {YUDI_GPU_ROUTE_GCC, "ddrss_gpu_axi", 0x81154},
        {YUDI_GPU_ROUTE_GCC, "gpu_memnoc", 0x81010},
        {YUDI_GPU_ROUTE_GCC, "gpu_snoc_dvm", 0x81018},
    };
    RouteFake f = {{0}, {0}};
    RouteCtx cc = {}, gcc = {};
    YudiMmio cc_io = route_io(&cc, &f, YUDI_GPU_ROUTE_GPUCC);
    YudiMmio gcc_io = route_io(&gcc, &f, YUDI_GPU_ROUTE_GCC);
    YudiGpuRouteRead r;

    assert(yudi_gpu_route_read_count() == 27);
    assert(sizeof(expected) / sizeof(expected[0]) == 27);
    for (unsigned i = 0; i < 27; ++i) {
        memset(&r, 0xa5, sizeof(r));
        assert(yudi_gpu_route_read(i, &cc_io, &gcc_io, &r) == 0);
        assert(r.window == expected[i].window);
        assert(r.offset == expected[i].offset);
        assert(r.value == 0x2000u + (r.window << 12) + r.offset / 4);
        assert(strcmp(yudi_gpu_route_name(i), expected[i].name) == 0);
    }
    assert(f.reads[YUDI_GPU_ROUTE_GPUCC] == 15);
    assert(f.reads[YUDI_GPU_ROUTE_GCC] == 12);
    assert(f.writes[YUDI_GPU_ROUTE_GPUCC] == 0);
    assert(f.writes[YUDI_GPU_ROUTE_GCC] == 0);
    assert(yudi_gpu_route_name(27) == NULL);
}

static void test_route_bad_arguments_are_rejected_before_mmio(void)
{
    RouteFake f = {{0}, {0}};
    RouteCtx cc = {}, gcc = {};
    YudiMmio cc_io = route_io(&cc, &f, YUDI_GPU_ROUTE_GPUCC);
    YudiMmio gcc_io = route_io(&gcc, &f, YUDI_GPU_ROUTE_GCC);
    YudiGpuRouteRead r;

    assert(yudi_gpu_route_read(27, &cc_io, &gcc_io, &r) == -1);
    assert(yudi_gpu_route_read(0, NULL, &gcc_io, &r) == -1);
    assert(yudi_gpu_route_read(0, &cc_io, NULL, &r) == -1);
    assert(yudi_gpu_route_read(0, &cc_io, &gcc_io, NULL) == -1);
    assert(f.reads[YUDI_GPU_ROUTE_GPUCC] == 0);
    assert(f.reads[YUDI_GPU_ROUTE_GCC] == 0);
    assert(f.writes[YUDI_GPU_ROUTE_GPUCC] == 0);
    assert(f.writes[YUDI_GPU_ROUTE_GCC] == 0);
}

int main(void)
{
    test_gbif_trace_samples_seven_times_without_writes();
    test_five_reads_and_physical_addresses();
    test_bad_arguments_are_rejected_before_mmio();
    test_prerequisite_screen_does_not_require_ahb();
    test_page_bias_translation_and_bounds();
    test_route_table_is_fixed_and_read_only();
    test_route_bad_arguments_are_rejected_before_mmio();
    puts("PASS: yudi GPU/GMU reads, route table, page bounds and prerequisite screen");
    return 0;
}
