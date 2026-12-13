/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU DDR-result binding for the neutral ICC commit core. */
#ifndef YUDI_ICC_COMMIT_GMU_H
#define YUDI_ICC_COMMIT_GMU_H

#include "yudi_gmu.h"
#include "yudi_icc_commit.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    YudiProviderLedger *ledger;
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiPlPlatformEvidence proof;
    uint32_t client_id, node_id;
    unsigned bucket, tcs;
    uint32_t tcs_wait_mask, timeout_us;
    const YudiVmCmd *baseline;
    unsigned baseline_count;
    /* Last-call attribution for logs, including the complete neutral result. */
    int last_error, last_transport_rc, last_cleanup_rc;
    uint8_t last_status;
    YudiIccCommitResult last_result;
} YudiIccCommitBinding;

void yudi_icc_commit_binding_init(YudiIccCommitBinding *);

/* YudiGmuOps.ddr_commit-compatible. Returns:
 * 0 only after a proven write and ledger publication;
 * 3 only for deterministic no-write rejection/no-change with no prior send;
 * 1/2 for submitted/unknown pending or timeout;
 * negative ICC errors for hard failures.
 * A partial or possibly-written batch never returns 3, even if the last
 * transport result was REJECTED. */
int yudi_icc_commit_ddr(void *cookie, uint32_t ib_kbps);

#ifdef __cplusplus
}
#endif
#endif
