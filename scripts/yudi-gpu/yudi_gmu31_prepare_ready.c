/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 GMU_PREPARE owner readiness evaluator. Freestanding. */
#include "yudi_gmu31_prepare_ready.h"

int yudi_gmu31_prepare_ready_eval(const YudiGmu31PrepareReadyFacts *facts,
                                  YudiGmu31PrepareReadyResult *out)
{
    uint32_t fail = 0u;

    if (!out) return -1;
    out->struct_version = YUDI_GMU31_PREPARE_READY_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->fail_mask = 0u;
    out->report = 0u;

    if (!facts || facts->struct_version != YUDI_GMU31_PREPARE_READY_VERSION ||
        facts->struct_size != (uint32_t)sizeof(*facts))
        return -1;

    if ((facts->prereq_mask & YUDI_GMU31_PREPARE_PREREQ_MASK) !=
        YUDI_GMU31_PREPARE_PREREQ_MASK)
        fail |= YUDI_GMU31_PREPARE_FAIL_PREREQ;
    if (facts->firmware_verified == 0u) fail |= YUDI_GMU31_PREPARE_FAIL_FIRMWARE;
    if (facts->hfi_tables_built == 0u)
        fail |= YUDI_GMU31_PREPARE_FAIL_HFI_TABLES;
    if (facts->cm3_released == 0u) fail |= YUDI_GMU31_PREPARE_FAIL_CM3;
    if (facts->hfi_started == 0u) fail |= YUDI_GMU31_PREPARE_FAIL_HFI_START;
    if (facts->last_error != 0) fail |= YUDI_GMU31_PREPARE_FAIL_ERROR;

    out->fail_mask = fail;
    out->report = fail == 0u ? 1u : 0u;
    return 0;
}

int yudi_gmu31_prepare_ready_should_report(
    const YudiGmu31PrepareReadyResult *result)
{
    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_PREPARE_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    return result->fail_mask == 0u && result->report == 1u ? 1 : 0;
}
