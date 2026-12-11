#include "yudi_gpu_access.h"

#include <stddef.h>

static const struct {
    unsigned role;
    uint32_t word;
} kReads[YUDI_GPU_ACCESS_READ_COUNT] = {
    {YUDI_GPU_WINDOW_GMU, 0x1f800u}, /* CM3_SYSRESET */
    {YUDI_GPU_WINDOW_GMU, 0x1f81cu}, /* CM3_FW_INIT_RESULT */
    {YUDI_GPU_WINDOW_GMU, 0x1f980u}, /* HFI_CTRL_STATUS */
    {YUDI_GPU_WINDOW_GPU, 0x3c45u},  /* GBIF_HALT */
    {YUDI_GPU_WINDOW_GPU, 0x3c46u},  /* GBIF_HALT_ACK */
};

int yudi_gpu_access_read(unsigned index, const YudiMmio *gpu,
                         const YudiMmio *gmu, YudiGpuAccessRead *out)
{
    const YudiMmio *io;
    uint32_t offset;

    if (!out || index >= YUDI_GPU_ACCESS_READ_COUNT) return -1;
    if (!gpu || !gpu->read || !gmu || !gmu->read) return -1;

    out->role = kReads[index].role;
    out->word = kReads[index].word;
    out->physical = 0;
    out->offset = 0;
    out->value = 0;
    if (yudi_gpu_kgsl_word_address(out->role, out->word,
                                  &out->physical, &offset))
        return -1;
    out->offset = offset;
    io = out->role == YUDI_GPU_WINDOW_GMU ? gmu : gpu;
    out->value = io->read(io->ctx, offset);
    return 0;
}

static int branch_missing(uint32_t value)
{
    return !(value & YUDI_GPU_BRANCH_ENABLE) ||
           (value & YUDI_GPU_BRANCH_CLK_OFF);
}

int yudi_gpu_gbif_trace(const YudiMmio *gpu, YudiGbifTrace *out)
{
    static const uint32_t sample_us[YUDI_GBIF_TRACE_SAMPLES] = {
        0, 10, 100, 1000, 10000, 50000, 100000
    };
    static const uint32_t delay_us[YUDI_GBIF_TRACE_SAMPLES - 1] = {
        10, 90, 900, 9000, 40000, 50000
    };

    if (out) out->sample_count = 0;
    if (!gpu || !gpu->read || !gpu->udelay || !out) return -1;
    for (unsigned i = 0; i < YUDI_GBIF_TRACE_SAMPLES; ++i) {
        uint32_t halt_offset, ack_offset;
        uint64_t physical;

        if (yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GPU, 0x3c45,
                                      &physical, &halt_offset) ||
            yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GPU, 0x3c46,
                                      &physical, &ack_offset))
            return -1;
        out->sample_us[i] = sample_us[i];
        out->samples[i].halt = gpu->read(gpu->ctx, halt_offset);
        out->samples[i].ack = gpu->read(gpu->ctx, ack_offset);
        out->sample_count = i + 1;
        if (i + 1 < YUDI_GBIF_TRACE_SAMPLES)
            gpu->udelay(gpu->ctx, delay_us[i]);
    }
    return 0;
}

int yudi_gpu_access_page_offset(uint32_t full_offset, uint32_t bias,
                                uint32_t *page_offset)
{
    if (!page_offset || full_offset < bias) return -1;
    uint32_t local = full_offset - bias;
    if (local > 0xffcu) return -1;
    *page_offset = local;
    return 0;
}

int yudi_gpu_access_prerequisites(const YudiMmio *gpucc,
                                  const YudiMmio *gcc, uint32_t *missing)
{
    static const struct {
        uint32_t offset;
        uint32_t bit;
        int is_gcc;
    } checks[] = {
        {0x913cu, YUDI_GPU_ACCESS_MISSING_CX_GMU, 0},
        {0x9144u, YUDI_GPU_ACCESS_MISSING_CXO, 0},
        {0x9148u, YUDI_GPU_ACCESS_MISSING_HUB_CX, 0},
        {0x93e8u, YUDI_GPU_ACCESS_MISSING_HUB_AON, 0},
        {0x81154u, YUDI_GPU_ACCESS_MISSING_AXI, 1},
        {0x81010u, YUDI_GPU_ACCESS_MISSING_MEMNOC, 1},
        {0x81018u, YUDI_GPU_ACCESS_MISSING_SNOC, 1},
    };

    if (!gpucc || !gpucc->read || !gcc || !gcc->read || !missing) return -1;
    *missing = 0;
    for (unsigned i = 0; i < sizeof(checks) / sizeof(checks[0]); ++i) {
        const YudiMmio *io = checks[i].is_gcc ? gcc : gpucc;
        if (branch_missing(io->read(io->ctx, checks[i].offset)))
            *missing |= checks[i].bit;
    }
    return 0;
}

static const struct {
    unsigned window;
    const char *name;
    uint32_t offset;
} kRoutes[] = {
    {YUDI_GPU_ROUTE_GPUCC, "gpu_debug_mux", 0x9564u},
    {YUDI_GPU_ROUTE_GPUCC, "gpu_debug_postdiv", 0x9270u},
    {YUDI_GPU_ROUTE_GPUCC, "gpu_debug_cbcr", 0x9274u},
    {YUDI_GPU_ROUTE_GPUCC, "ahb", 0x911cu},
    {YUDI_GPU_ROUTE_GPUCC, "crc_ahb", 0x9120u},
    {YUDI_GPU_ROUTE_GPUCC, "cx_apb", 0x912cu},
    {YUDI_GPU_ROUTE_GPUCC, "hub_ahb_div", 0x9430u},
    {YUDI_GPU_ROUTE_GPUCC, "hub_rcg_cmd", 0x93ecu},
    {YUDI_GPU_ROUTE_GPUCC, "hub_rcg_cfg", 0x93f0u},
    {YUDI_GPU_ROUTE_GPUCC, "cx_gdscr", 0x9108u},
    {YUDI_GPU_ROUTE_GPUCC, "cx_hw_ctrl", 0x953cu},
    {YUDI_GPU_ROUTE_GPUCC, "gmu_rcg_cmd", 0x9318u},
    {YUDI_GPU_ROUTE_GPUCC, "gmu_rcg_cfg", 0x931cu},
    {YUDI_GPU_ROUTE_GPUCC, "xo_rcg_cmd", 0x9010u},
    {YUDI_GPU_ROUTE_GPUCC, "xo_rcg_cfg", 0x9014u},
    {YUDI_GPU_ROUTE_GCC, "gcc_debug_mux", 0x72000u},
    {YUDI_GPU_ROUTE_GCC, "gcc_debug_postdiv", 0x72004u},
    {YUDI_GPU_ROUTE_GCC, "gcc_debug_cbcr", 0x72008u},
    {YUDI_GPU_ROUTE_GCC, "gcc_xo_div4_cbcr", 0x7200cu},
    {YUDI_GPU_ROUTE_GCC, "gcc_measure_ctl", 0x72038u},
    {YUDI_GPU_ROUTE_GCC, "gcc_measure_status", 0x7203cu},
    {YUDI_GPU_ROUTE_GCC, "gpu_gpll0_branches", 0x62000u},
    {YUDI_GPU_ROUTE_GCC, "gpll0_vote", 0x62018u},
    {YUDI_GPU_ROUTE_GCC, "gpu_cfg_ahb", 0x81004u},
    {YUDI_GPU_ROUTE_GCC, "ddrss_gpu_axi", 0x81154u},
    {YUDI_GPU_ROUTE_GCC, "gpu_memnoc", 0x81010u},
    {YUDI_GPU_ROUTE_GCC, "gpu_snoc_dvm", 0x81018u},
};

unsigned yudi_gpu_route_read_count(void)
{
    return sizeof(kRoutes) / sizeof(kRoutes[0]);
}

const char *yudi_gpu_route_name(unsigned index)
{
    return index < yudi_gpu_route_read_count() ? kRoutes[index].name : NULL;
}

int yudi_gpu_route_read(unsigned index, const YudiMmio *gpucc,
                        const YudiMmio *gcc, YudiGpuRouteRead *out)
{
    const YudiMmio *io;

    if (!out || index >= yudi_gpu_route_read_count()) return -1;
    if (!gpucc || !gpucc->read || !gcc || !gcc->read) return -1;

    io = kRoutes[index].window == YUDI_GPU_ROUTE_GCC ? gcc : gpucc;
    out->window = kRoutes[index].window;
    out->offset = kRoutes[index].offset;
    out->value = io->read(io->ctx, kRoutes[index].offset);
    return 0;
}
