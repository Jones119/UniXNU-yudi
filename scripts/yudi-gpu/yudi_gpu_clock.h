#ifndef YUDI_GPU_CLOCK_H
#define YUDI_GPU_CLOCK_H

#include <stdbool.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* gpucc-waipio.c, pinned yudi kernel commit 202c7eaa. Both registers use
 * bit0 as the branch enable request; no RCG/PLL/BCR register is touched. */
#define YUDI_GPU_AHB_CLK_OFFSET 0x911cu
#define YUDI_GPU_CRC_AHB_CLK_OFFSET 0x9120u
#define YUDI_GPU_CX_APB_CLK_OFFSET 0x912cu
#define YUDI_GPU_SMMU_HLOS1_CLK_OFFSET 0x7000u
#define YUDI_AHB_TRACE_SAMPLES 7u
#define YUDI_GPU_BRANCH_ENABLE (1u << 0)
#define YUDI_GPU_BRANCH_CLK_OFF (1u << 31)
#define YUDI_GPU_BRANCH_NOC_FSM_MASK (0x7u << 28)
#define YUDI_GPU_BRANCH_NOC_FSM_ON (0x2u << 28)
#define YUDI_GPU_BRANCH_STATUS_MASK \
    (YUDI_GPU_BRANCH_CLK_OFF | YUDI_GPU_BRANCH_NOC_FSM_MASK)
#define YUDI_GPU_BRANCH_POLLS 200u
#define YUDI_GPU_BRANCH_POLL_DELAY_US 1u
#define YUDI_GPU_AHB_HALT_DELAY_US 10u

/* Enable returns 1 when this call changed bit0, 0 when already requested,
 * and a negative errno-style value on failure. Disable clears bit0 only for
 * a request previously created by this probe; other bits are preserved.
 *
 * AHB uses BRANCH_HALT_DELAY: after an enable/disable request, wait 10 us
 * and do not interpret bit31 as a readiness failure. SMMU HLOS1 uses
 * BRANCH_HALT_VOTED: enable polls the official halt condition for up to
 * 200 x 1 us; disable does not poll because voted disable takes the delayed
 * branch in clk_branch_wait(). On enable timeout, clear bit0 only if this
 * call set it; returns -5. */
typedef struct {
    int rc;
    unsigned write_count;
    unsigned sample_count;
    uint32_t before;
    uint32_t write_value;
    uint32_t crc_before;
    uint32_t crc_after;
    uint32_t cx_apb_before;
    uint32_t cx_apb_after;
    uint32_t sample_us[YUDI_AHB_TRACE_SAMPLES];
    uint32_t samples[YUDI_AHB_TRACE_SAMPLES];
    uint32_t delays[YUDI_AHB_TRACE_SAMPLES - 1u];
} YudiAhbTrace;

/* One diagnostic RMW and reads at nominal 0/1/10/50/100/500/1000us.
 * No retry, readiness verdict, disable or rollback. Returns 1 when this call
 * changed bit0, 0 when it was already set, negative on invalid arguments. */
int yudi_gpu_ahb_trace(const YudiMmio *gpucc, YudiAhbTrace *trace);
int yudi_gpu_ahb_enable(const YudiMmio *gpucc);
int yudi_gpu_ahb_disable(const YudiMmio *gpucc);
int yudi_gpu_smmu_hlos1_enable(const YudiMmio *gpucc);
int yudi_gpu_smmu_hlos1_disable(const YudiMmio *gpucc);

#ifdef __cplusplus
}
#endif
#endif
