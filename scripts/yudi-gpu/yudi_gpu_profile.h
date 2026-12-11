/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* yudi/SM8475 stock resource facts and read-only register decoding.
 *
 * Sources: yudi runtime FDT archived at logs/yudi-dram-20261203/runtime.dts,
 * Xiaomi yudi-t-oss 202c7eaa (gpucc-waipio.c, clk-branch.c, clk-rcg2.c,
 * gdsc-regulator.c, arm-smmu.c). These constants are not proof that an XNU
 * clock/reset/RPMh/SMMU provider exists or that a window is accessible.
 */
#ifndef YUDI_GPU_PROFILE_H
#define YUDI_GPU_PROFILE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GPUCC_BASE 0x03d90000ull
#define YUDI_GPUCC_SIZE 0xa000u

#define YUDI_GPU_SIMPLIFIED_GMU_BASE 0x03d6a000ull
#define YUDI_GPU_SIMPLIFIED_GMU_SIZE 0x35000u

enum {
    YUDI_GPU_WINDOW_GPU,
    YUDI_GPU_WINDOW_GMU,
    YUDI_GPU_WINDOW_PDC,
    YUDI_GPU_WINDOW_AO,
    YUDI_GPU_WINDOW_RSCC,
    YUDI_GPU_WINDOW_SMMU,
    YUDI_GPU_WINDOW_COUNT
};

typedef struct {
    const char *name;
    uint64_t base;
    uint32_t size;
} YudiGpuWindow;

const YudiGpuWindow *yudi_gpu_stock_window(unsigned role);
int yudi_gpu_range_contains(const YudiGpuWindow *outer, const YudiGpuWindow *inner);
int yudi_gpu_ranges_overlap(const YudiGpuWindow *a, const YudiGpuWindow *b);

/* gen7_reg.h/KGSL register indices are dwords relative to the GPU register
 * base 0x03d00000. Translate word*4 to a physical address and require it to
 * lie inside the selected stock GPU or GMU window. Returns 0 and the window
 * byte offset on success, -1 for unsupported windows, overflow or bounds. */
int yudi_gpu_kgsl_word_address(unsigned role, uint32_t word,
                               uint64_t *physical, uint32_t *offset);

/* Byte offsets inside GPUCC (gpucc-waipio.c and stock FDT). */
enum {
    YUDI_GPUCC_CX_GDSCR = 0x9108,
    YUDI_GPUCC_CX_HW_CTRL = 0x953c,
    YUDI_GPUCC_GX_GDSCR = 0x905c,
    YUDI_GPUCC_GX_DOMAIN_MISC3 = 0x9504,
    YUDI_GPUCC_CX_GMU_CLK = 0x913c,
    YUDI_GPUCC_GX_GMU_CLK = 0x90bc,
    YUDI_GPUCC_GMU_RCG_CMD = 0x9318,
    YUDI_GPUCC_GMU_RCG_CFG = 0x931c,
    YUDI_GPUCC_XO_RCG_CMD = 0x9010,
    YUDI_GPUCC_XO_RCG_CFG = 0x9014,
    YUDI_GPUCC_AHB_CLK = 0x911c,
    YUDI_GPUCC_CXO_CLK = 0x9144,
    YUDI_GPUCC_HUB_CX_INT_CLK = 0x9148,
    YUDI_GPUCC_HLOS1_SMMU_CLK = 0x7000,
    YUDI_GPUCC_CX_BCR = 0x9104,
    YUDI_GPUCC_GMU_BCR = 0x9314,
    YUDI_GPUCC_GX_BCR = 0x9058,
    YUDI_GPUCC_FREQ_LIMITER_BCR = 0x9538
};

/* DT clock and reset indices from qcom,gpucc-waipio.h. */
enum {
    YUDI_GPUCC_CLK_AHB = 0,
    YUDI_GPUCC_CLK_CX_GMU = 4,
    YUDI_GPUCC_CLK_CXO = 7,
    YUDI_GPUCC_CLK_GX_GMU = 16,
    YUDI_GPUCC_CLK_HLOS1_SMMU = 18,
    YUDI_GPUCC_CLK_HUB_CX_INT = 22,
    YUDI_GPUCC_RESET_CX_BCR = 1,
    YUDI_GPUCC_RESET_GMU_BCR = 5,
    YUDI_GPUCC_RESET_GX_BCR = 6,
    YUDI_GPUCC_RESET_FREQ_LIMITER = 8
};

enum {
    YUDI_GPU_GDSC_PWR_ON = 1u << 31,
    YUDI_GPU_GDSC_HW_CONTROL = 1u << 1,
    YUDI_GPU_GDSC_SW_COLLAPSE = 1u << 0,
    YUDI_GPU_GMEM_CLAMP_IO = 1u << 0,
    YUDI_GPU_BRANCH_CLK_OFF = 1u << 31,
    YUDI_GPU_BRANCH_ENABLE = 1u << 0,
    YUDI_GPU_RCG_ROOT_OFF = 1u << 31,
    YUDI_GPU_RCG_ROOT_EN = 1u << 1,
    YUDI_GPU_RCG_UPDATE = 1u << 0,
    YUDI_GPU_RCG_DIRTY_CFG = 1u << 4,
    YUDI_GPU_RCG_SRC_SEL_SHIFT = 8,
    YUDI_GPU_RCG_SRC_SEL_MASK = 0x7u << 8,
    YUDI_GPU_RCG_SRC_DIV_MASK = 0x1fu,
    YUDI_GPU_RCG_MODE_SHIFT = 12,
    YUDI_GPU_RCG_MODE_MASK = 0x3u << 12,
    YUDI_GPU_RCG_HW_CLK_CTRL = 1u << 20
};

typedef struct {
    unsigned pwr_on, hw_control, sw_collapse;
} YudiGpuGdsc;

typedef struct {
    unsigned enable, clock_off, ready;
} YudiGpuBranch;

typedef struct {
    unsigned root_off, root_en, update, dirty_cfg;
    unsigned src_sel, src_div, mode, hw_clk_ctrl;
} YudiGpuRcgSnapshot;

void yudi_gpu_decode_gdsc(uint32_t value, YudiGpuGdsc *out);
void yudi_gpu_decode_branch(uint32_t value, YudiGpuBranch *out);
void yudi_gpu_decode_rcg(uint32_t cmd, uint32_t cfg, YudiGpuRcgSnapshot *out);

/* The stock #iommu-cells=<2> translations from arm_smmu_of_xlate():
 * first cell = SMR ID, second = SMR mask (not ASID, bank or PASID). */
enum {
    YUDI_GPU_SMMU_ROLE_USER,
    YUDI_GPU_SMMU_ROLE_LPAC,
    YUDI_GPU_SMMU_ROLE_SECURE,
    YUDI_GPU_SMMU_ROLE_GMU,
    YUDI_GPU_SMMU_ROLE_COUNT
};

typedef struct {
    uint32_t phandle, id, mask;
    uint32_t legacy_smr;
} YudiGpuSmmuRoute;

int yudi_gpu_smmu_decode(uint32_t phandle, uint32_t id, uint32_t mask,
                         YudiGpuSmmuRoute *out);
int yudi_gpu_smmu_route(unsigned role, YudiGpuSmmuRoute *out);
int yudi_gpu_smmu_matches(const YudiGpuSmmuRoute *route, uint32_t sid);

typedef enum {
    YUDI_GPU_SMR_NEW_SLOT = 0,
    YUDI_GPU_SMR_REUSE = 1,
    YUDI_GPU_SMR_CONFLICT = -1,
    YUDI_GPU_SMR_INVALID = -2
} YudiGpuSmrRelation;

/* Linux arm_smmu_find_sme() semantics for two valid legacy SMR routes:
 * REUSE when `next` is wholly covered by `existing`; CONFLICT when their
 * matched SID sets intersect without that full containment. Reuse of an SMR
 * never implies reuse of its S2CR/context bank. */
int yudi_gpu_smmu_smr_relation(const YudiGpuSmmuRoute *existing,
                               const YudiGpuSmmuRoute *next);

#ifdef __cplusplus
}
#endif
#endif
