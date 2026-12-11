#ifndef YUDI_GPU_RCG_H
#define YUDI_GPU_RCG_H

#include <stdbool.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RCG_CMD_UPDATE (1u << 0)
#define YUDI_RCG_CMD_ROOT_EN (1u << 1)
#define YUDI_RCG_CMD_ROOT_OFF (1u << 31)
#define YUDI_RCG_CFG_SRC_DIV_MASK 0x1fu
#define YUDI_RCG_CFG_SRC_SEL_SHIFT 8
#define YUDI_RCG_CFG_SRC_SEL_MASK (0x7u << 8)
#define YUDI_RCG_CFG_MODE_MASK (0x3u << 12)
#define YUDI_RCG_CFG_HW_CLK_CTRL (1u << 20)
#define YUDI_RCG_CFG_UPDATE_MASK \
    (YUDI_RCG_CFG_SRC_DIV_MASK | YUDI_RCG_CFG_SRC_SEL_MASK | \
     YUDI_RCG_CFG_MODE_MASK | YUDI_RCG_CFG_HW_CLK_CTRL)
#define YUDI_RCG_UPDATE_POLLS 500u

typedef struct {
    uint32_t cmd;
    unsigned hid_width;
} YudiGpuRcg;

/* One explicit __clk_rcg2_configure()+update_config() primitive.
 *
 * This is NOT the complete Linux clock provider: callers must first validate
 * parent rates, branch state, prepare/enable ownership and whether they need
 * the safe-CXO enable/disable path. pre_div_raw is F()'s hardware value
 * (GMU200=2, HUB150=3), src_sel=6 for GPLL0_OUT_MAIN_DIV, and hw_clk_ctrl=1
 * for both yudi GMU and HUB RCGs.
 *
 * ROOT_EN is caller-owned: safe enable/disable explicitly force it before
 * configure and clear it afterwards. UPDATE uses CMD RMW and is polled up to
 * 500 x 1 us; timeout returns -16 (-EBUSY) without clearing ROOT_EN or rolling
 * back CFG. No M/N/D registers are touched because both RCGs have mnd_width=0. */
int yudi_gpu_rcg_configure(const YudiMmio *gpucc, YudiGpuRcg rcg,
                           uint32_t pre_div_raw, uint32_t src_sel,
                           unsigned hw_clk_ctrl);

/* Minimal clk_rcg2_set_force_enable()/clear_force_enable() register write:
 * RMW CMD bit1. Unlike Linux's set_force_enable(), this does not poll
 * ROOT_OFF until the root is on; a future hardware sequence must sample that
 * state explicitly and decide whether to continue. */
int yudi_gpu_rcg_force_root(const YudiMmio *gpucc, YudiGpuRcg rcg,
                            bool force);

/* Poll CMD ROOT_OFF until clear, at most 500 reads with 1 us delays between
 * failed polls. Returns -16 if still off after the final poll. The vendor
 * set_force_enable() only warns on timeout; A1 treats it as fatal before CFG. */
int yudi_gpu_rcg_wait_root_on(const YudiMmio *gpucc, YudiGpuRcg rcg);

/* Poll CMD UPDATE clear using the same 500 x 1 us boundary as configure(). */
int yudi_gpu_rcg_wait_update_clear(const YudiMmio *gpucc, YudiGpuRcg rcg);

/* Explicit safe-config enable/disable sequences for yudi GMU/HUB/XO.
 * Enable configures the requested GPLL0_DIV row with HW_CLK_CTRL; disable
 * configures standalone CXO (src0, pre_div_raw=1), including for HUB whose
 * frequency table does not contain CXO. Both always attempt to clear ROOT_EN
 * after configure, matching clk_rcg2_enable/disable. They do NOT prepare or
 * enable parents/branches, cache current_freq, implement set_rate, vote GCC
 * GPLL0, or roll back CFG on error. */
int yudi_gpu_rcg_safe_enable(const YudiMmio *gpucc, YudiGpuRcg rcg,
                             uint32_t pre_div_raw, uint32_t src_sel);
int yudi_gpu_rcg_safe_disable(const YudiMmio *gpucc, YudiGpuRcg rcg);

#ifdef __cplusplus
}
#endif
#endif
