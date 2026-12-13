/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Gated ICC/RSC aggregate commit orchestration.
 *
 * This module has no GMU, MMIO, RPMh or DDR dependency. The platform
 * transport is the only writer and must report explicitly whether each
 * payload was not submitted, submitted, or whether that fact is unknown.
 * A successful commit requires every planned payload to complete and the
 * platform proof to be accepted by the ledger. */
#ifndef YUDI_ICC_COMMIT_H
#define YUDI_ICC_COMMIT_H

#include <stdint.h>
#include "yudi_icc_txn.h"
#include "yudi_provider_ledger.h"
#include "yudi_voter_model.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_ICC_COMMIT_MAX_COMMANDS = YUDI_ICC_TXN_MAX_COMMANDS,
    YUDI_ICC_COMMIT_MAX_TIMEOUT_US = 10000000u,
    YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US = 1000000u,
};

enum {
    YUDI_ICC_COMMIT_OK = 0,
    YUDI_ICC_COMMIT_ERR_INPUT = -70,
    YUDI_ICC_COMMIT_ERR_STATE = -71,
    YUDI_ICC_COMMIT_ERR_EVIDENCE = -72,
    YUDI_ICC_COMMIT_ERR_PLAN = -73,
    YUDI_ICC_COMMIT_ERR_RETAINED = -74,
    YUDI_ICC_COMMIT_ERR_COMMIT = -75,
};

/* Neutral transport results. The numeric pending/timeout/rejected values
 * intentionally match the board DDR convention, but this core never includes
 * or depends on the GMU header. */
enum {
    YUDI_ICC_XFER_OK = 0,
    YUDI_ICC_XFER_PENDING = 1,
    YUDI_ICC_XFER_TIMEOUT = 2,
    YUDI_ICC_XFER_REJECTED = 3,
};

/* Explicit per-call submission evidence. UNKNOWN is zero so a zero-initialized
 * output can never be mistaken for a deterministic non-submission. */
typedef enum {
    YUDI_ICC_SUBMISSION_UNKNOWN = 0,
    YUDI_ICC_SUBMISSION_NOT_SUBMITTED = 1,
    YUDI_ICC_SUBMISSION_SUBMITTED = 2,
} YudiIccSubmission;

typedef enum {
    YUDI_ICC_COMMIT_STATUS_NONE = 0,
    YUDI_ICC_COMMIT_STATUS_COMMITTED = 1,
    YUDI_ICC_COMMIT_STATUS_NO_CHANGE = 2,
    YUDI_ICC_COMMIT_STATUS_REJECTED = 3,
    YUDI_ICC_COMMIT_STATUS_PENDING = 4,
    YUDI_ICC_COMMIT_STATUS_TIMEOUT = 5,
    YUDI_ICC_COMMIT_STATUS_FAILED = 6,
    YUDI_ICC_COMMIT_STATUS_PROTOCOL = 7,
} YudiIccCommitStatus;

typedef struct {
    uint32_t timeout_us;
    const YudiVmCmd *baseline;
    unsigned baseline_count;
} YudiIccCommitConfig;

typedef struct {
    /* Send one planned payload. Return 0 only after proven completion.
     * PENDING/TIMEOUT/REJECTED use the neutral XFER values. Every call must
     * set *submission to NOT_SUBMITTED or SUBMITTED; leaving it zero means
     * UNKNOWN and is treated as "may have been written".
     *
     * NOT_SUBMITTED is valid only with XFER_REJECTED, complete==0,
     * cleanup_rc==0 and an unchanged generation. complete==1, cleanup
     * failure, XFER_OK or PENDING/TIMEOUT together with NOT_SUBMITTED are
     * protocol violations. proof is platform-owned. */
    int (*send_segment)(void *cookie, unsigned tcs,
                        const YudiVmCmd *commands,
                        const YudiIccTxnSegment *segment,
                        uint32_t timeout_us, uint32_t observed_generation,
                        YudiPlPlatformEvidence *proof,
                        unsigned *submission, unsigned *complete,
                        int *cleanup_rc);
    void *cookie;
} YudiIccCommitTransport;

typedef struct {
    uint32_t command_count, segment_count;
    uint32_t ledger_generation;
    uint32_t transport_calls, submitted_segments, succeeded_segments;
    uint32_t segments_done;
    /* active/last segment index, or -1 before planning/no-change. */
    int active_segment, last_segment;
    int transport_rc, cleanup_rc;
    unsigned last_complete;      /* complete output of the last transport call */
    uint8_t status;               /* YudiIccCommitStatus */
    uint8_t submission;           /* last call's YudiIccSubmission */
    uint8_t sent;                 /* at least one SUBMITTED or UNKNOWN call */
    uint8_t no_change, complete;
    /* retained: transaction/TCS state must not be released or blindly retried.
     * hardware_retained: a possibly active/half-written payload also needs
     * physical resource retention. ledger_unsynced: no successful
     * yudi_pl_observe_commit publication; independent of hardware retention. */
    uint8_t retained, hardware_retained, ledger_unsynced;
    uint8_t partial_send;         /* any earlier successful or uncertain payload followed by non-complete batch */
    uint8_t generation_changed_after_send;
    uint8_t protocol_error;
    /* True only for deterministic pre-write rejection (or explicit
     * NOT_SUBMITTED with no prior success, clean cleanup and no generation
     * change after a call). The GMU adapter may map this to retryable 3. */
    uint8_t safe_reject;
} YudiIccCommitResult;

int yudi_icc_commit_build(YudiProviderLedger *, unsigned bucket,
                          uint32_t tcs_wait_mask, YudiVmCmd *commands,
                          unsigned capacity, unsigned *count);

/* Plan and execute one gated commit. OK + no_change means the exact baseline
 * is already fresh and no transport call was made. OK without no_change means
 * all payloads completed and the ledger accepted the platform proof. On every
 * return, inspect retained/hardware_retained/ledger_unsynced independently. */
int yudi_icc_commit_run(YudiProviderLedger *, const YudiIccTxnEvidence *,
                        const YudiIccCommitTransport *,
                        YudiPlPlatformEvidence *proof,
                        unsigned bucket, uint32_t tcs_wait_mask,
                        unsigned tcs, const YudiIccCommitConfig *,
                        YudiIccCommitResult *);

#ifdef __cplusplus
}
#endif
#endif
