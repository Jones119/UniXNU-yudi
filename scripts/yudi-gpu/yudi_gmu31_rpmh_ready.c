/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 RPMH owner readiness evaluator. Freestanding. */
#include "yudi_gmu31_rpmh_ready.h"

int yudi_gmu31_rpmh_ready_eval(const YudiGmu31RpmhReadyFacts *facts,
                               YudiGmu31RpmhReadyResult *out)
{
    uint32_t fail = 0u;

    if (!out) return -1;
    out->struct_version = YUDI_GMU31_RPMH_READY_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->fail_mask = 0u;
    out->report = 0u;

    if (!facts || facts->struct_version != YUDI_GMU31_RPMH_READY_VERSION ||
        facts->struct_size != (uint32_t)sizeof(*facts))
        return -1;

    if (facts->transport_ready == 0u) fail |= YUDI_GMU31_RPMH_FAIL_TRANSPORT;
    if (facts->drv_id != YUDI_GMU31_RPMH_EXPECTED_DRV_ID)
        fail |= YUDI_GMU31_RPMH_FAIL_DRV_ID;
    if (facts->active_tcs_completed == 0u) fail |= YUDI_GMU31_RPMH_FAIL_TCS;
    if (facts->irq_or_poll_acked == 0u) fail |= YUDI_GMU31_RPMH_FAIL_ACK;
    if (facts->in_flight != 0u) fail |= YUDI_GMU31_RPMH_FAIL_IN_FLIGHT;
    if (facts->last_error != 0) fail |= YUDI_GMU31_RPMH_FAIL_ERROR;

    out->fail_mask = fail;
    out->report = fail == 0u ? 1u : 0u;
    return 0;
}

int yudi_gmu31_rpmh_ready_should_report(
    const YudiGmu31RpmhReadyResult *result)
{
    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_RPMH_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    return result->fail_mask == 0u && result->report == 1u ? 1 : 0;
}
