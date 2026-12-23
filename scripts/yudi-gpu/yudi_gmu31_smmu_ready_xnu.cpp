/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 SMMU owner reporter glue. Reports only YUDI_GMU31_READY_SMMU when
 * every required SMMU fact passes yudi_gmu31_smmu_ready_should_report(). */
#include "yudi_gmu31_ready.h"
#include "yudi_gmu31_smmu_ready.h"

extern "C" int yudi_gmu31_smmu_ready_submit(
    const YudiGmu31SmmuReadyFacts *facts, YudiGmu31SmmuReadyResult *out)
{
    int rc = yudi_gmu31_smmu_ready_eval(facts, out);
    if (rc != 0) return rc;
    if (!yudi_gmu31_smmu_ready_should_report(out)) return 0;
    return yudi_gmu31_ready_report(YUDI_GMU31_READY_SMMU);
}
