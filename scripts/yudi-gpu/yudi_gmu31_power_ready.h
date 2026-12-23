/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 POWER owner readiness producer (freestanding, host-testable).
 *
 * Truthful predicate aligned with DitingAdrenoClocks.c (CX GDSC 0x9108 /
 * HW_CTRL 0x953c) and yudi_cx_power.c: reports YUDI_GMU31_READY_POWER only
 * when the board window is valid, GDSCR is readable and not owned by another
 * hardware controller, and HW_CTRL bit31 (PWR_ON) is asserted with no error. */
#ifndef YUDI_GMU31_POWER_READY_H
#define YUDI_GMU31_POWER_READY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_PWR_READY_VERSION 1u
#define YUDI_GMU31_PWR_GDSCR_HW_CONTROL (1u << 1)
#define YUDI_GMU31_PWR_HW_CTRL_PWR_ON (1u << 31)

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t window_valid;
    uint32_t gdscr_read_ok;
    uint32_t hw_ctrl_read_ok;
    uint32_t gdscr;
    uint32_t hw_ctrl;
    int32_t last_error;
} YudiGmu31PowerReadyFacts;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t fail_mask;
    uint32_t report;
} YudiGmu31PowerReadyResult;

enum {
    YUDI_GMU31_PWR_FAIL_WINDOW = 1u << 0,
    YUDI_GMU31_PWR_FAIL_GDSCR_READ = 1u << 1,
    YUDI_GMU31_PWR_FAIL_HW_CTRL_READ = 1u << 2,
    YUDI_GMU31_PWR_FAIL_HW_OWNED = 1u << 3,
    YUDI_GMU31_PWR_FAIL_CX_NOT_ON = 1u << 4,
    YUDI_GMU31_PWR_FAIL_ERROR = 1u << 5,
};

int yudi_gmu31_power_ready_eval(const YudiGmu31PowerReadyFacts *facts,
                                YudiGmu31PowerReadyResult *out);
int yudi_gmu31_power_ready_should_report(
    const YudiGmu31PowerReadyResult *result);
int yudi_gmu31_power_ready_submit(const YudiGmu31PowerReadyFacts *facts,
                                  YudiGmu31PowerReadyResult *out);

#ifdef __cplusplus
}
#endif
#endif
