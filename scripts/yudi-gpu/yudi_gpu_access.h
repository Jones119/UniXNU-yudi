#ifndef YUDI_GPU_ACCESS_H
#define YUDI_GPU_ACCESS_H

#include "yudi_gpu_profile.h"
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_GPU_ACCESS_CM3_SYSRESET = 0,
    YUDI_GPU_ACCESS_FW_INIT_RESULT,
    YUDI_GPU_ACCESS_HFI_CTRL_STATUS,
    YUDI_GPU_ACCESS_GBIF_HALT,
    YUDI_GPU_ACCESS_GBIF_HALT_ACK,
    YUDI_GPU_ACCESS_READ_COUNT
};

enum {
    YUDI_GPU_ACCESS_MISSING_CX_GMU = 1u << 0,
    YUDI_GPU_ACCESS_MISSING_CXO = 1u << 1,
    YUDI_GPU_ACCESS_MISSING_HUB_CX = 1u << 2,
    YUDI_GPU_ACCESS_MISSING_HUB_AON = 1u << 3,
    YUDI_GPU_ACCESS_MISSING_AXI = 1u << 4,
    YUDI_GPU_ACCESS_MISSING_MEMNOC = 1u << 5,
    YUDI_GPU_ACCESS_MISSING_SNOC = 1u << 6
};

typedef struct {
    unsigned role;
    uint32_t word;
    uint64_t physical;
    uint32_t offset;
    uint32_t value;
} YudiGpuAccessRead;

/* Decode and perform one fixed read. Index is checked before any MMIO.
 * There is deliberately no write API and no fabricated bus-error return:
 * YudiMmio.read returns a value and cannot report a bus fault or hang. */
int yudi_gpu_access_read(unsigned index, const YudiMmio *gpu,
                         const YudiMmio *gmu, YudiGpuAccessRead *out);

/* Read-only screen for existing CX/HUB and GCC bus requests. AHB bit0 and
 * RCG configuration are deliberately not required. missing is a bitmask;
 * return 0 even when one or more entries are missing, -1 for invalid I/O. */
int yudi_gpu_access_prerequisites(const YudiMmio *gpucc,
                                  const YudiMmio *gcc, uint32_t *missing);

enum {
    YUDI_GPU_ROUTE_GPUCC = 0,
    YUDI_GPU_ROUTE_GCC
};

typedef struct {
    unsigned window;
    uint32_t offset;
    uint32_t value;
} YudiGpuRouteRead;

/* Fixed read-only route table for the GPUCC/GCC clock and debug registers
 * collected from the yudi-t-oss source. There is no write API. */
unsigned yudi_gpu_route_read_count(void);
const char *yudi_gpu_route_name(unsigned index);
int yudi_gpu_route_read(unsigned index, const YudiMmio *gpucc,
                        const YudiMmio *gcc, YudiGpuRouteRead *out);

/* Convert a full-stock-window offset to a 4KiB mapping offset. The page starts
 * at full-window `bias`; offsets before it or beyond 0xffc are rejected. */
int yudi_gpu_access_page_offset(uint32_t full_offset, uint32_t bias,
                                uint32_t *page_offset);

#define YUDI_GBIF_TRACE_SAMPLES 7

typedef struct {
    uint32_t halt;
    uint32_t ack;
} YudiGbifSample;

typedef struct {
    unsigned sample_count;
    uint32_t sample_us[YUDI_GBIF_TRACE_SAMPLES];
    YudiGbifSample samples[YUDI_GBIF_TRACE_SAMPLES];
} YudiGbifTrace;

/* Read HALT/ACK at nominal 0/10/100us/1/10/50/100ms. No writes, retries,
 * clear or interpretation is performed. The caller supplies a GPU-window IO;
 * offsets are translated from KGSL words before calling gpu->read. */
int yudi_gpu_gbif_trace(const YudiMmio *gpu, YudiGbifTrace *out);

#ifdef __cplusplus
}
#endif
#endif
