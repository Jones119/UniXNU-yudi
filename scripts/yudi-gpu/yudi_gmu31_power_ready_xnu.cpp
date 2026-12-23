/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 POWER owner reporter glue. Reports only YUDI_GMU31_READY_POWER when
 * every required CX power fact passes yudi_gmu31_power_ready_should_report(). */
#include "yudi_gmu31_power_ready.h"
#include "yudi_gmu31_ready.h"

extern "C" int yudi_gmu31_power_ready_submit(
    const YudiGmu31PowerReadyFacts *facts, YudiGmu31PowerReadyResult *out)
{
    int rc = yudi_gmu31_power_ready_eval(facts, out);
    if (rc != 0) return rc;
    if (!yudi_gmu31_power_ready_should_report(out)) return 0;
    return yudi_gmu31_ready_report(YUDI_GMU31_READY_POWER);
}
