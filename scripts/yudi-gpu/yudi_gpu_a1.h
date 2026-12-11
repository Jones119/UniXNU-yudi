#ifndef YUDI_GPU_A1_H
#define YUDI_GPU_A1_H

#include "yudi_gpu_rcg.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bounded A1 experiment for the 2026-12-09 stage3b state. This is not a
 * clock provider and does not touch GPUCC PLLs, GX/BCR, GMU windows, IOMMU
 * or firmware. It performs one transaction and always rolls back changes it
 * created before returning. */
#define YUDI_A1_GCC_GPLL0_MODE 0x00000u
#define YUDI_A1_GCC_GPLL0_OPMODE 0x00004u
#define YUDI_A1_GCC_GPLL0_L_VAL 0x00010u
#define YUDI_A1_GCC_GPLL0_ALPHA 0x00014u
#define YUDI_A1_GCC_GPLL0_USER_CTL 0x00018u
#define YUDI_A1_GCC_GPLL0_VOTE 0x62018u
#define YUDI_A1_GCC_GPU_GPLL0_BRANCH 0x62000u
#define YUDI_A1_GCC_GPU_GPLL0_DIV_BIT (1u << 16)
#define YUDI_A1_GCC_GPU_CFG_AHB 0x81004u
#define YUDI_A1_GCC_DDRSS_GPU_AXI 0x81154u
#define YUDI_A1_GCC_GPU_MEMNOC 0x81010u
#define YUDI_A1_GCC_GPU_SNOC_DVM 0x81018u

#define YUDI_A1_GPUCC_GMU_RCG 0x9318u
#define YUDI_A1_GPUCC_HUB_RCG 0x93ecu
#define YUDI_A1_GPUCC_AHB 0x911cu
#define YUDI_A1_GPUCC_HUB_CX_DIV 0x942cu
#define YUDI_A1_GPUCC_HUB_AHB_DIV 0x9430u
#define YUDI_A1_GPUCC_CX_GMU 0x913cu
#define YUDI_A1_GPUCC_CXO 0x9144u
#define YUDI_A1_GPUCC_HUB_CX 0x9148u
#define YUDI_A1_GPUCC_HUB_AON 0x93e8u

#define YUDI_A1_GPLL0_LOCK (1u << 31)
#define YUDI_A1_GPLL0_OUTCTRL (1u << 0)
#define YUDI_A1_GPLL0_FSM_VOTE_RUN (1u << 25)
#define YUDI_A1_GPLL0_POSTDIV_MASK (0xfu << 10)
#define YUDI_A1_GPLL0_POSTDIV_DIV2 (1u << 10)
#define YUDI_A1_GPLL0_VOTE_BIT (1u << 0)
#define YUDI_A1_BRANCH_ENABLE (1u << 0)
#define YUDI_A1_BRANCH_DELAY_US 10u
#define YUDI_A1_GMU_CFG 0x00100602u
#define YUDI_A1_HUB_CFG 0x00100603u

enum {
    YUDI_A1_PHASE_NONE = 0,
    YUDI_A1_PHASE_PREREQUISITE,
    YUDI_A1_PHASE_GCC,
    YUDI_A1_PHASE_GMU,
    YUDI_A1_PHASE_HUB,
    YUDI_A1_PHASE_AHB,
    YUDI_A1_PHASE_ROLLBACK,
};

enum {
    YUDI_A1_OBS_BEFORE = 0,
    YUDI_A1_OBS_GCC_REQUEST,
    YUDI_A1_OBS_GMU_CONFIGURED,
    YUDI_A1_OBS_HUB_CONFIGURED,
    YUDI_A1_OBS_AHB_SAMPLED,
    YUDI_A1_OBS_ROLLBACK_DONE,
};

typedef void (*YudiA1ObserveFn)(void *ctx, unsigned phase);

typedef struct {
    int phase;
    int error_phase;
    int rollback_rc;
    unsigned gcc_created;
    unsigned ahb_created;
    unsigned gmu_attempted;
    unsigned hub_attempted;
    unsigned gmu_cfg_written;
    unsigned hub_cfg_written;
    unsigned gmu_programmed;
    unsigned hub_programmed;
    unsigned ahb_readback;
    unsigned ahb_held; /* bit0 remained set after the delay; not clock-ready proof */
    unsigned retained;  /* shared GCC/AHB request bits left set for safety */
    unsigned fatal;     /* RCG restoration failed: keep ROOT_EN and CX */
    unsigned keep_cx;   /* stage4 must skip CX collapse */
    uint32_t gcc_before;
    uint32_t gmu_cmd_before;
    uint32_t gmu_cfg_before;
    uint32_t hub_cmd_before;
    uint32_t hub_cfg_before;
    uint32_t ahb_before;
    uint32_t hub_cx_div;
    uint32_t hub_ahb_div;
} YudiGpuA1Result;

/* 0 means the experiment and cleanup completed; check ahb_held and observer
 * samples for the actual result. Negative values are prerequisite/IO/timeout
 * failures. Rollback is always attempted for state created by this call. */
int yudi_gpu_a1_run(const YudiMmio *gpucc, const YudiMmio *gcc,
                    YudiA1ObserveFn observe, void *observe_ctx,
                    YudiGpuA1Result *result);

#ifdef __cplusplus
}
#endif
#endif
