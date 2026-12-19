/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Build a lease/commit ICC command plan from the real aggregated voter model.
 *
 * The caller owns the YudiVmModel populated from real yudi topology/cmd-db
 * data and current client requests; this module performs no cmd-db lookup and
 * no I/O. It maps yudi_vm_batch() output to YudiIccLeaseCommand entries and
 * rejects non-apps voter commands (lease plan contract requires slot/voter 0),
 * empty plans and zero commands. No command table or board constant lives
 * here. */
#ifndef YUDI_ICC_CMD_PLAN_H
#define YUDI_ICC_CMD_PLAN_H

#include "yudi_icc_lease.h"
#include "yudi_voter_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_ICCP_MAX_COMMANDS 16u

enum {
    YUDI_ICCP_OK = 0,
    YUDI_ICCP_ERR_INPUT = -1,
    YUDI_ICCP_ERR_STATE = -2,
    YUDI_ICCP_ERR_VOTER = -3,
    YUDI_ICCP_ERR_PLAN = -4,
};

/* Build commands for one TCS from model bucket. All emitted commands must be
 * voter 0 (apps) and fit the lease plan contract; otherwise fail closed. */
int yudi_iccp_build_from_model(
    const YudiVmModel *model, unsigned bucket, uint32_t tcs_wait_mask,
    uint32_t tcs, YudiIccLeaseCommand out[YUDI_ICCP_MAX_COMMANDS],
    uint32_t *out_count);

#ifdef __cplusplus
}
#endif
#endif
