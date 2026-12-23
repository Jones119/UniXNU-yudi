/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 GMU_PREPARE owner reporter glue. Reports only
 * YUDI_GMU31_READY_GMU_PREPARE when every prerequisite and GMU fact passes. */
#include "yudi_gmu31_prepare_ready.h"
#include "yudi_gmu31_ready.h"

extern "C" int yudi_gmu31_prepare_ready_submit(
    const YudiGmu31PrepareReadyFacts *facts, YudiGmu31PrepareReadyResult *out)
{
    int rc = yudi_gmu31_prepare_ready_eval(facts, out);
    if (rc != 0) return rc;
    if (!yudi_gmu31_prepare_ready_should_report(out)) return 0;
    return yudi_gmu31_ready_report(YUDI_GMU31_READY_GMU_PREPARE);
}
