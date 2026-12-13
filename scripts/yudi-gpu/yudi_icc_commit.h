/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Gated ICC/RSC aggregate commit orchestration.
 *
 * This module connects the provider ledger and the transaction planner to a
 * platform-owned transport. It performs no MMIO, RPMh or DDR access itself and
 * never grants permission: the transport is the only writer and must prove
 * real hardware completion. A commit is reported successful only when every
 * planned payload completed, the ledger generation and census stayed current
 * and the platform commit evidence was accepted by the ledger.
 *
 * The GMU-facing contract remains int ddr_commit(void *cookie, uint32_t
 * ib_kbps); yudi_icc_commit_ddr() has exactly that signature and returns 0 only
 * after the checks above pass. It does not invent completion. */
#ifndef YUDI_ICC_COMMIT_H
#define YUDI_ICC_COMMIT_H

#include <stdint.h>
#include "yudi_gmu.h"
#include "yudi_icc_txn.h"
#include "yudi_provider_ledger.h"
#include "yudi_voter_model.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_ICC_COMMIT_MAX_COMMANDS = YUDI_ICC_TXN_MAX_COMMANDS,
    /* Stock RPMh uses a 10 s timeout. Durations outside this bound are
     * rejected instead of being clamped, so a caller cannot silently extend
     * a hardware wait. */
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

/* Classification of the last transport segment. The detailed ICC error code
 * stays in YudiIccCommitResult.transport_rc / the caller's binding; this enum
 * only tells ddr_commit which S1 result to return. */
typedef enum {
    YUDI_ICC_COMMIT_STATUS_NONE = 0,
    YUDI_ICC_COMMIT_STATUS_COMMITTED = 1,
    YUDI_ICC_COMMIT_STATUS_PENDING = 2,
    YUDI_ICC_COMMIT_STATUS_TIMEOUT = 3,
    YUDI_ICC_COMMIT_STATUS_FAILED = 4,
} YudiIccCommitStatus;

typedef struct {
    uint32_t timeout_us;
    /* Optional exact baseline from an earlier confirmed batch. A no-change
     * decision additionally requires baseline_confirmed and
     * rsc_freshness_confirmed in the transaction evidence. */
    const YudiVmCmd *baseline;
    unsigned baseline_count;
} YudiIccCommitConfig;

typedef struct {
    /* Send one planned payload through the platform transport. Return 0 only
     * after the hardware finished. Report YUDI_GMU_DDR_PENDING or
     * YUDI_GMU_DDR_TIMEOUT when the request was submitted but completion was
     * not proven; these values are forwarded unchanged by ddr_commit(). Any
     * other nonzero value is a hard failure. *complete must be 1 only for
     * proven completion; an unknown value (for example 2) is not success.
     * *cleanup_rc reports the release step and must be 0 before another
     * payload may run. proof is platform-owned: the transport may update
     * rsc_generation, ownership/lock/order and freshness. This module only
     * fills completion, ledger generation, observed generation and voter. */
    int (*send_segment)(void *cookie, unsigned tcs,
                        const YudiVmCmd *commands,
                        const YudiIccTxnSegment *segment,
                        uint32_t timeout_us, uint32_t observed_generation,
                        YudiPlPlatformEvidence *proof,
                        unsigned *complete, int *cleanup_rc);
    void *cookie;
} YudiIccCommitTransport;

typedef struct {
    uint32_t command_count, segment_count, segments_done;
    uint32_t ledger_generation;
    int transport_rc, cleanup_rc;
    uint8_t status; /* YudiIccCommitStatus of the last segment */
    uint8_t sent, no_change, complete, retained;
} YudiIccCommitResult;

/* Build one voter's sorted aggregate command template from a recomputed
 * ledger. Only nodes referenced by an occupied request are marked for the AMC
 * commit list, matching qcom_icc_pre_aggregate() semantics. capacity must be
 * at least YUDI_VM_MAX_BCMS. No transport or ledger publication occurs. */
int yudi_icc_commit_build(YudiProviderLedger *, unsigned bucket,
                          uint32_t tcs_wait_mask, YudiVmCmd *commands,
                          unsigned capacity, unsigned *count);

/* Plan and execute one fully gated commit. The transaction evidence must be
 * internally consistent and match the live ledger generation, census and
 * voter. On success the platform proof is handed to
 * yudi_pl_observe_commit(); on any failure the ledger is not advanced and the
 * caller must retain RSC resources. This function never programs RSC. */
int yudi_icc_commit_run(YudiProviderLedger *, const YudiIccTxnEvidence *,
                        const YudiIccCommitTransport *,
                        YudiPlPlatformEvidence *proof,
                        unsigned bucket, uint32_t tcs_wait_mask,
                        unsigned tcs, const YudiIccCommitConfig *,
                        YudiIccCommitResult *);

/* Bound adapter for YudiGmuOps.ddr_commit. The ledger must already contain an
 * active request for (client_id, node_id) whose peak_kbps equals ib_kbps, and
 * the platform proof must be initialized before the call. A no-change skip is
 * not accepted here: the GMU release requires a proven commit.
 *
 * Return values use the S1 convention without changing its meaning:
 * YUDI_GMU_DDR_COMMITTED (0) only after a proven write, YUDI_GMU_DDR_TIMEOUT
 * (2) for a transport timeout, YUDI_GMU_DDR_PENDING (1) for submitted but
 * unproven completion (including a no-change skip), and the fine-grained
 * negative YUDI_ICC_COMMIT_ERR_* value for every other failure. The detailed
 * cause is also stored in the binding's last_* fields for logging. */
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
    /* Last-call attribution for logs. ddr_commit() may return 1/2 instead of
     * the detailed ICC error; this keeps the original code and transport
     * status available without changing the GMU signature. */
    int last_error, last_transport_rc, last_cleanup_rc;
    uint8_t last_status; /* YudiIccCommitStatus */
} YudiIccCommitBinding;

void yudi_icc_commit_binding_init(YudiIccCommitBinding *);
int yudi_icc_commit_ddr(void *cookie, uint32_t ib_kbps);

#ifdef __cplusplus
}
#endif
#endif
