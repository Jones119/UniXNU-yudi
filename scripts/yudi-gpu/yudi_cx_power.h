#ifndef YUDI_CX_POWER_H
#define YUDI_CX_POWER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Offsets are relative to the separately mapped GPUCC and RSC DRV windows. */
#define YUDI_CX_GDSCR_OFFSET 0x9108u
#define YUDI_CX_HW_CTRL_OFFSET 0x953cu
#define YUDI_CX_SW_COLLAPSE (1u << 0)
#define YUDI_CX_HW_CONTROL (1u << 1)
#define YUDI_CX_PWR_ON (1u << 31)
#define YUDI_CX_GDS_TIMEOUT_US 500u
#define YUDI_CX_CLK_DIS_WAIT_SHIFT 12u
#define YUDI_CX_CLK_DIS_WAIT_MASK (0xfu << YUDI_CX_CLK_DIS_WAIT_SHIFT)
#define YUDI_CX_CLK_DIS_WAIT_MAX 15u

typedef struct {
    unsigned armed;
    uint32_t original;
} YudiCxClkDisWait;

#define YUDI_RSC_TCS_OFFSET 0xd00u
#define YUDI_RSC_TCS_STRIDE 672u
#define YUDI_RSC_CMD_STRIDE 20u
#define YUDI_RSC_IRQ_CLEAR 0x08u
#define YUDI_RSC_WAIT_COMPLETE 0x10u
#define YUDI_RSC_CONTROL 0x14u
#define YUDI_RSC_STATUS 0x18u
#define YUDI_RSC_CMD_ENABLE 0x1cu
#define YUDI_RSC_CMD_MSGID 0x30u
#define YUDI_RSC_CMD_ADDR 0x34u
#define YUDI_RSC_CMD_DATA 0x38u
#define YUDI_RSC_CMD_STATUS 0x3cu
#define YUDI_RSC_TCS_AMC_ENABLE (1u << 16)
#define YUDI_RSC_TCS_TRIGGER (1u << 24)
#define YUDI_RSC_MSGID_WRITE_WAIT (8u | (1u << 8) | (1u << 16))
#define YUDI_RSC_CMD_STATUS_COMPLETE (1u << 16)
#define YUDI_RSC_ACTIVE_TCS_COUNT 3u

/* Real cmd-db v4 / 88C492BC: cx.lvl address 0x30000, vlvl 0x180 at hlvl 6. */
#define YUDI_CX_CMD_DB_ADDR 0x30000u
#define YUDI_CX_HLVL_180 6u

typedef uint32_t (*YudiMmioReadFn)(void *ctx, uint32_t offset);
typedef void (*YudiMmioWriteFn)(void *ctx, uint32_t offset, uint32_t value);
typedef void (*YudiMmioDelayFn)(void *ctx, uint32_t us);

typedef struct {
    YudiMmioReadFn read;
    YudiMmioWriteFn write;
    YudiMmioDelayFn udelay;
    void *ctx;
} YudiMmio;

uint32_t yudi_rsc_tcs_reg(unsigned tcs, uint32_t reg);
uint32_t yudi_rsc_cmd_reg(unsigned tcs, unsigned command, uint32_t reg);

/* Single source of truth for clock-probe control-flow classification. */
enum {
    YUDI_CLOCK_STAGE_INVALID = -1,
    YUDI_CLOCK_STAGE_COMMON_VOTE = 0,
    YUDI_CLOCK_STAGE_EXIT_18 = 18,
    YUDI_CLOCK_STAGE_EXIT_20 = 20,
    YUDI_CLOCK_STAGE_EXIT_25 = 25,
    YUDI_CLOCK_STAGE_EXIT_26 = 26,
    YUDI_CLOCK_STAGE_EXIT_28 = 28,
    YUDI_CLOCK_STAGE_EXIT_29 = 29,
    YUDI_CLOCK_STAGE_EXIT_30 = 30,
    YUDI_CLOCK_STAGE_EXIT_40 = 40,
};
/* Invalid: 0, 27, >30 except 40.  Early-exit values return before mapping or
 * CX vote.  Every other accepted stage uses the one common CX vote. */
int yudi_clock_stage_classify(unsigned stage);

/* Optional software-quarantine filter for lock-on writers.  available()
 * returns nonzero when the TCS is not RETAINED/blocked.  The hardware idle
 * criteria are identical to yudi_rsc_find_active_tcs(). */
typedef unsigned (*YudiRscTcsAvailableFn)(void *ctx, unsigned tcs);
int yudi_rsc_find_active_tcs_filtered(const YudiMmio *rsc, unsigned *tcs,
                                      YudiRscTcsAvailableFn available,
                                      void *available_ctx);
/* TCS0-2 only; returns -2 if no ACTIVE TCS is demonstrably idle. */
int yudi_rsc_find_active_tcs(const YudiMmio *rsc, unsigned *tcs);
/* One ARC command. Timeout leaves registers untouched for postmortem. */
int yudi_rsc_send_single(const YudiMmio *rsc, unsigned tcs,
                         uint32_t address, uint32_t data);

/* Enable only after validating SW-collapsed, not-PWR_ON, not-HW_CONTROL.
 * On timeout it sets the current GDSCR collapse bit and returns -5. */
int yudi_cx_gdsc_enable(const YudiMmio *gpucc, uint32_t *original);
/* Read-modify-write current GDSCR; original is log-only. This performs the
 * collapse write but does not poll for PWR_ON-off. */
int yudi_cx_gdsc_collapse(const YudiMmio *gpucc, uint32_t original);

/* Diagnostic-only CLK_DIS_WAIT[15:12] RMW. set() remembers the original
 * field even when no write is needed; restore() uses the current GDSCR and
 * changes only that field. Returns 1 for a register write, 0 for no write,
 * and negative on invalid I/O/arguments or a failed restore. */
int yudi_cx_gdsc_clk_dis_wait(const YudiMmio *gpucc, unsigned *value);
int yudi_cx_gdsc_set_clk_dis_wait(const YudiMmio *gpucc, unsigned value,
                                  YudiCxClkDisWait *state);
int yudi_cx_gdsc_restore_clk_dis_wait(const YudiMmio *gpucc,
                                      YudiCxClkDisWait *state);

#ifdef __cplusplus
}
#endif
#endif
