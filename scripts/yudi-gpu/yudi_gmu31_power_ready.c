/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 POWER owner readiness evaluator. Freestanding: no libc, no IOKit,
 * no allocation, no global/static writable state, no MMIO writes. */
#include "yudi_gmu31_power_ready.h"

int yudi_gmu31_power_ready_eval(const YudiGmu31PowerReadyFacts *facts,
                                YudiGmu31PowerReadyResult *out)
{
    uint32_t fail = 0u;

    if (!out) return -1;
    out->struct_version = YUDI_GMU31_PWR_READY_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->fail_mask = 0u;
    out->report = 0u;

    if (!facts || facts->struct_version != YUDI_GMU31_PWR_READY_VERSION ||
        facts->struct_size != (uint32_t)sizeof(*facts))
        return -1;

    if (facts->window_valid == 0u) fail |= YUDI_GMU31_PWR_FAIL_WINDOW;
    if (facts->gdscr_read_ok == 0u) fail |= YUDI_GMU31_PWR_FAIL_GDSCR_READ;
    if (facts->hw_ctrl_read_ok == 0u) fail |= YUDI_GMU31_PWR_FAIL_HW_CTRL_READ;
    if (facts->gdscr_read_ok != 0u &&
        (facts->gdscr & YUDI_GMU31_PWR_GDSCR_HW_CONTROL) != 0u)
        fail |= YUDI_GMU31_PWR_FAIL_HW_OWNED;
    if (facts->hw_ctrl_read_ok != 0u &&
        (facts->hw_ctrl & YUDI_GMU31_PWR_HW_CTRL_PWR_ON) == 0u)
        fail |= YUDI_GMU31_PWR_FAIL_CX_NOT_ON;
    if (facts->last_error != 0) fail |= YUDI_GMU31_PWR_FAIL_ERROR;

    out->fail_mask = fail;
    out->report = fail == 0u ? 1u : 0u;
    return 0;
}

int yudi_gmu31_power_ready_should_report(
    const YudiGmu31PowerReadyResult *result)
{
    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_PWR_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    return result->fail_mask == 0u && result->report == 1u ? 1 : 0;
}
