/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 ICC_RELEASE owner readiness evaluator. Freestanding. */
#include "yudi_gmu31_icc_ready.h"

int yudi_gmu31_icc_ready_eval(const YudiGmu31IccReadyFacts *facts,
                              YudiGmu31IccReadyResult *out)
{
    uint32_t fail = 0u;

    if (!out) return -1;
    out->struct_version = YUDI_GMU31_ICC_READY_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->fail_mask = 0u;
    out->report = 0u;

    if (!facts || facts->struct_version != YUDI_GMU31_ICC_READY_VERSION ||
        facts->struct_size != (uint32_t)sizeof(*facts))
        return -1;

    if (facts->cmd_db_loaded == 0u) fail |= YUDI_GMU31_ICC_FAIL_CMD_DB;
    if ((facts->bcm_mask & YUDI_GMU31_ICC_BCM_ALL_MASK) !=
        YUDI_GMU31_ICC_BCM_ALL_MASK)
        fail |= YUDI_GMU31_ICC_FAIL_BCM;
    if (facts->release_committed == 0u) fail |= YUDI_GMU31_ICC_FAIL_COMMIT;
    if (facts->lease_active == 0u) fail |= YUDI_GMU31_ICC_FAIL_LEASE;
    if (facts->last_error != 0) fail |= YUDI_GMU31_ICC_FAIL_ERROR;

    out->fail_mask = fail;
    out->report = fail == 0u ? 1u : 0u;
    return 0;
}

int yudi_gmu31_icc_ready_should_report(const YudiGmu31IccReadyResult *result)
{
    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_ICC_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    return result->fail_mask == 0u && result->report == 1u ? 1 : 0;
}
