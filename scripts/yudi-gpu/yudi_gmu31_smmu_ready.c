/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 SMMU owner readiness evaluator. Freestanding. */
#include "yudi_gmu31_smmu_ready.h"

int yudi_gmu31_smmu_ready_eval(const YudiGmu31SmmuReadyFacts *facts,
                               YudiGmu31SmmuReadyResult *out)
{
    uint32_t fail = 0u;

    if (!out) return -1;
    out->struct_version = YUDI_GMU31_SMMU_READY_VERSION;
    out->struct_size = (uint32_t)sizeof(*out);
    out->fail_mask = 0u;
    out->report = 0u;

    if (!facts || facts->struct_version != YUDI_GMU31_SMMU_READY_VERSION ||
        facts->struct_size != (uint32_t)sizeof(*facts))
        return -1;

    if (facts->audit_passed == 0u) fail |= YUDI_GMU31_SMMU_FAIL_AUDIT;
    if (facts->streams_bound == 0u) fail |= YUDI_GMU31_SMMU_FAIL_STREAMS;
    if (facts->context_bank_programmed == 0u)
        fail |= YUDI_GMU31_SMMU_FAIL_CONTEXT;
    if (facts->ttbr_nonzero == 0u) fail |= YUDI_GMU31_SMMU_FAIL_TTBR;
    if (facts->fault_count != 0u) fail |= YUDI_GMU31_SMMU_FAIL_FAULT;
    if (facts->last_error != 0) fail |= YUDI_GMU31_SMMU_FAIL_ERROR;

    out->fail_mask = fail;
    out->report = fail == 0u ? 1u : 0u;
    return 0;
}

int yudi_gmu31_smmu_ready_should_report(
    const YudiGmu31SmmuReadyResult *result)
{
    if (!result) return 0;
    if (result->struct_version != YUDI_GMU31_SMMU_READY_VERSION ||
        result->struct_size != (uint32_t)sizeof(*result))
        return 0;
    return result->fail_mask == 0u && result->report == 1u ? 1 : 0;
}
