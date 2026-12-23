/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 ICC_RELEASE owner reporter glue. Reports only
 * YUDI_GMU31_READY_ICC_RELEASE when every required ICC fact passes. */
#include "yudi_gmu31_icc_ready.h"
#include "yudi_gmu31_ready.h"

extern "C" int yudi_gmu31_icc_ready_submit(
    const YudiGmu31IccReadyFacts *facts, YudiGmu31IccReadyResult *out)
{
    int rc = yudi_gmu31_icc_ready_eval(facts, out);
    if (rc != 0) return rc;
    if (!yudi_gmu31_icc_ready_should_report(out)) return 0;
    return yudi_gmu31_ready_report(YUDI_GMU31_READY_ICC_RELEASE);
}
