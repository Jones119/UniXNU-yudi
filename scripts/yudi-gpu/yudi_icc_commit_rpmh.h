/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Gated ICC -> RPMh commit transport backend.
 *
 * This module is the production-shaped `YudiIccCommitTransport.send_segment`
 * implementation. It converts one planned YudiIccTxnSegment into RPMh commands
 * and drives yudi_rpmh_transport_execute() through caller-supplied TCS geometry
 * and register ops (for example yudi_rpmh_xnu_platform()).
 *
 * Default state is read-only. A zero-initialized backend refuses every segment
 * with NOT_SUBMITTED/XFER_REJECTED before any register access. Writes require
 * an explicit YudiIccRpmhAuth with the documented magic, version, size,
 * write_enable and token, passed to yudi_iccr_authorize(). There is no
 * boot-arg, environment variable, default authorization or call site, and the
 * authorization itself is an integration gate, not hardware attestation.
 *
 * Completion criteria (all required for a claimed success):
 *   - transport returned YUDI_RPMH_OK with a clean cleanup;
 *   - issued_mask, complete_mask and enable_mask all cover every command;
 *   - the TCS reported idle and is not retained.
 * A bounded timeout, a partially completed payload or complete status bits
 * without the driver IRQ/global idle evidence is never reported as success.
 *
 * Every failure after a register write poisons the backend permanently: later
 * segments are refused with YUDI_ICCR_ERR_POISONED, so a half-written payload
 * cannot be laundered into a retry or a second write. A repeated submission of
 * the same (ledger generation, TCS, command payload) after a successful send is
 * refused and poisons the backend (YUDI_ICCR_ERR_DUPLICATE).
 *
 * Multi-payload plans are supported. yudi_rpmh_transport_execute() leaves a
 * successful transaction in YUDI_RPMH_STATE_DONE, so the backend rearms that
 * exact transport (DONE -> IDLE) before each payload; a RETAINED or BUSY
 * transport is a real state error and is refused (RETAINED also poisons)
 * instead of being reset into a fresh attempt.
 *
 * The per-payload segment commit_mask/wait_mask are derived from the same
 * command flags by yudi_icc_txn_plan(). A caller whose flags disagree with the
 * segment masks is refused with YUDI_ICCR_ERR_SEGMENT before any write, so a
 * TCS is never triggered with a commit/wait set the plan did not choose.
 *
 * This module owns no DDR path: yudi_iccr_ddr_enabled() is always 0 and DDR
 * commits stay disabled. It writes no platform evidence (RSC generation,
 * freshness, boot session) and no eligibility, stage gate, release_ready or
 * CM3 state.
 */
#ifndef YUDI_ICC_COMMIT_RPMH_H
#define YUDI_ICC_COMMIT_RPMH_H

#include <stdint.h>

#include "yudi_icc_commit.h"
#include "yudi_rpmh_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_ICCR_MAGIC 0x59494352u /* "YICR" */
#define YUDI_ICCR_VERSION 1u
#define YUDI_ICCR_AUTH_MAGIC 0x59494341u /* "YICA" */
#define YUDI_ICCR_AUTH_TOKEN 0x59494354u /* "YICT" */
#define YUDI_ICCR_MAX_COMMANDS YUDI_RPMH_MAX_COMMANDS
#define YUDI_ICCR_TRACKED_SUBMISSIONS 8u

enum {
    YUDI_ICCR_OK = 0,
    YUDI_ICCR_ERR_INPUT = -240,
    YUDI_ICCR_ERR_STATE = -241,
    /* Not authorized: read-only refusal, no register access. */
    YUDI_ICCR_ERR_AUTH = -242,
    /* Sticky poison: a previous write failed or a duplicate was refused. */
    YUDI_ICCR_ERR_POISONED = -243,
    YUDI_ICCR_ERR_DUPLICATE = -244,
    YUDI_ICCR_ERR_SEGMENT = -245,
    YUDI_ICCR_ERR_PLATFORM = -246,
};

/* Explicit write authorization. Zero initialization is read-only. */
typedef struct {
    uint32_t magic;   /* YUDI_ICCR_AUTH_MAGIC */
    uint32_t version; /* YUDI_ICCR_VERSION */
    uint32_t struct_size;
    uint32_t write_enable; /* must be 1 */
    uint32_t token;        /* YUDI_ICCR_AUTH_TOKEN */
} YudiIccRpmhAuth;

/* Caller-owned geometry and register ops for the mapped RSC DRV window. The
 * values are copied; the pointers are not retained. */
typedef struct {
    const YudiRpmhTcsDesc *tcs;
    const YudiRpmhRegOps *ops;
} YudiIccRpmhPlatform;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t armed;
    uint32_t poisoned;
    int poison_reason;
    uint32_t tcs_id;
    uint32_t attempts;
    uint32_t refused;
    uint32_t transport_calls;
    uint32_t submitted_segments;
    uint32_t completed_segments;
    uint32_t duplicate_refusals;
    uint32_t ack_failures;
    uint32_t partial_completions;
    int last_transport_rc;
    uint32_t last_submission;
    uint32_t last_complete;
    int last_error;
    YudiRpmhResult last_result;
    YudiRpmhTcsDesc tcs;
    YudiRpmhRegOps ops;
    YudiRpmhTransport transport;
    /* Bounded ring of accepted (generation, digest) submissions. */
    uint32_t track_head;
    uint32_t track_count;
    uint32_t track_generation[YUDI_ICCR_TRACKED_SUBMISSIONS];
    uint64_t track_digest[YUDI_ICCR_TRACKED_SUBMISSIONS];
} YudiIccRpmhBackend;

/* DDR submission stays disabled: always 0. */
unsigned yudi_iccr_ddr_enabled(void);

/* Zero-initialize the storage before the first init. Re-initializing an armed
 * or poisoned backend is refused so authorization and poison cannot be
 * laundered away. */
int yudi_iccr_init(YudiIccRpmhBackend *backend);

/* Enable the write path for one boot/session. Requires a non-NULL auth with the
 * documented magic/version/size/write_enable/token plus a platform with a
 * non-NULL TCS descriptor and ops bundle. Authorization is one-shot per init.
 * Without it the backend stays read-only. */
int yudi_iccr_authorize(YudiIccRpmhBackend *backend, const YudiIccRpmhAuth *auth,
                        const YudiIccRpmhPlatform *platform);

/* Latch the sticky poison with the first reason. Returns YUDI_ICCR_ERR_POISONED
 * (or the earlier reason if already poisoned). */
int yudi_iccr_poison(YudiIccRpmhBackend *backend, int reason);

unsigned yudi_iccr_poisoned(const YudiIccRpmhBackend *backend);
unsigned yudi_iccr_armed(const YudiIccRpmhBackend *backend);

/* Build the commit-core transport adapter. Returns YUDI_ICCR_OK when the handle
 * is initialized; the resulting transport is usable read-only before
 * authorization (every send is a deterministic NOT_SUBMITTED rejection). */
int yudi_iccr_transport(YudiIccRpmhBackend *backend,
                        YudiIccCommitTransport *out_transport);

/* YudiIccCommitTransport.send_segment implementation. The return value is the
 * neutral commit-core protocol (YUDI_ICC_XFER_*); the specific refusal reason
 * is recorded in backend->last_error. Refusals never touch the register ops;
 * only an authorized, non-poisoned, well-formed segment can reach
 * yudi_rpmh_transport_execute().
 *
 * Direct callers (not the commit core) must inspect cleanup_rc: a return of
 * YUDI_ICC_XFER_OK with a non-zero *cleanup_rc means the commands completed but
 * the TCS cleanup failed. That is not a clean commit, the backend is poisoned,
 * and the payload state must be retained. Only XFER_OK with *complete == 1 and
 * *cleanup_rc == 0 is success. */
int yudi_iccr_send(void *cookie, unsigned tcs, const YudiVmCmd *commands,
                   const YudiIccTxnSegment *segment, uint32_t timeout_us,
                   uint32_t observed_generation,
                   YudiPlPlatformEvidence *proof, unsigned *submission,
                   unsigned *complete, int *cleanup_rc);

#ifdef __cplusplus
}
#endif
#endif
