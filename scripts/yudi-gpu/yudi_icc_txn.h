/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Offline ICC transaction segmentation and ordered-completion state.
 * This module has no MMIO, device context, transport or send permission.
 * Segmentation follows pinned yudi-t-oss 202c7eaa drivers/interconnect/qcom/
 * bcm-voter.c tcs_list_gen: keep one VCD group within a payload and set COMMIT
 * on its last command. rpmh_write_batch waits for each payload in order. */
#ifndef YUDI_ICC_TXN_H
#define YUDI_ICC_TXN_H

#include <stdint.h>
#include "yudi_voter_model.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_ICC_TXN_MAX_COMMANDS = 64,
    YUDI_ICC_TXN_MAX_SEGMENTS = 4,
    YUDI_ICC_TXN_PAYLOAD_CMDS = 16
};

enum {
    YUDI_ICC_TXN_OK = 0,
    YUDI_ICC_TXN_INPUT = -1,
    YUDI_ICC_TXN_EVIDENCE = -2,
    YUDI_ICC_TXN_CAPACITY = -3,
    YUDI_ICC_TXN_GROUP_TOO_LARGE = -4,
    YUDI_ICC_TXN_ORDER = -5,
    YUDI_ICC_TXN_DATA = -6,
    YUDI_ICC_TXN_STATE = -7,
    YUDI_ICC_TXN_VOTER = -8
};

typedef struct {
    uint32_t voter_index;
    uint32_t ledger_generation, observed_generation;
    uint8_t topology_complete;
    uint8_t all_clients_current;
    uint8_t ledger_recomputed;
    uint8_t ownership_current;
    uint8_t unified_lock_held;
    uint8_t cross_voter_order_valid;
    uint8_t tcs_wait;
    /* Optional no-change baseline. A confirmed exact command baseline is
     * necessary but not sufficient to skip a commit: RSC freshness must also
     * be confirmed by a separate runtime mechanism. */
    uint8_t baseline_confirmed;
    uint8_t rsc_freshness_confirmed;
    uint32_t baseline_generation;
} YudiIccTxnEvidence;

typedef struct {
    uint16_t first_command;
    uint16_t command_count;
    uint8_t first_vcd, last_vcd;
    uint32_t commit_mask;
    uint32_t wait_mask;
} YudiIccTxnSegment;

typedef struct {
    unsigned command_count;
    unsigned segment_count;
    unsigned requires_multiple_payloads;
    uint32_t ledger_generation;
    YudiIccTxnSegment segments[YUDI_ICC_TXN_MAX_SEGMENTS];
} YudiIccTxnPlan;

/* Validate sorted VCD command templates and pack whole VCD groups into
 * payloads of at most 16 commands. A group is never split. This produces a
 * plan only: callers still need a separately authorized transport and a
 * fresh ownership/aggregation review before any hardware write. */
int yudi_icc_txn_plan(const YudiVmCmd *cmds, unsigned count,
                      const YudiIccTxnEvidence *, YudiIccTxnPlan *);

typedef enum {
    YUDI_ICC_TXN_EXEC_EMPTY = 0,
    YUDI_ICC_TXN_EXEC_READY,
    YUDI_ICC_TXN_EXEC_BUSY,
    YUDI_ICC_TXN_EXEC_RETAINED,
    YUDI_ICC_TXN_EXEC_COMPLETE
} YudiIccTxnExecState;

typedef struct {
    const YudiIccTxnPlan *plan;
    unsigned next_segment;
    unsigned active_segment;
    YudiIccTxnExecState state;
    int last_transport_rc, last_cleanup_rc;
    uint32_t completion_seen;
} YudiIccTxnExec;

void yudi_icc_txn_exec_init(YudiIccTxnExec *, const YudiIccTxnPlan *);
int yudi_icc_txn_exec_next(YudiIccTxnExec *, uint32_t observed_generation,
                           unsigned transport_ready, unsigned *segment);
/* transport_rc==0, complete==1 and cleanup_rc==0 are all required. Any other
 * outcome, including a missing/mismatched current generation, retains the TCS
 * resources and permanently blocks later segments. */
int yudi_icc_txn_exec_done(YudiIccTxnExec *, unsigned segment,
                           uint32_t observed_generation,
                           int transport_rc, unsigned complete,
                           int cleanup_rc);
/* Any generation change while a segment is active retains the transaction. */
int yudi_icc_txn_exec_generation(YudiIccTxnExec *, uint32_t observed_generation);
/* decision=1 requires an exact confirmed baseline, matching generation and
 * separately confirmed RSC freshness. Otherwise decision=0. Evidence errors
 * return nonzero and leave decision untouched. No hardware access occurs. */
int yudi_icc_txn_no_change(const YudiVmCmd *current, unsigned current_count,
                           const YudiVmCmd *baseline, unsigned baseline_count,
                           const YudiIccTxnEvidence *, unsigned *decision);

#ifdef __cplusplus
}
#endif
#endif
