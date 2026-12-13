/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_commit.h"

static void commit_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static int commit_ledger_current(const YudiProviderLedger *l,
                                 uint32_t generation, uint32_t voter_index)
{
    return l && generation != 0 && voter_index <= 1 &&
           l->recompute_generation == generation && !l->candidate_dirty &&
           l->current_shared_aggregate &&
           l->all_clients_current && l->census_shared_asserted &&
           l->topology_complete && l->session_bound &&
           l->voter_index == voter_index &&
           yudi_pl_runtime_floors_current(l);
}

int yudi_icc_commit_build(YudiProviderLedger *l, unsigned bucket,
                          uint32_t tcs_wait_mask, YudiVmCmd *commands,
                          unsigned capacity, unsigned *count)
{
    int rc;

    if (!l || !commands || !count || bucket >= YUDI_VM_BUCKETS ||
        capacity < YUDI_VM_MAX_BCMS)
        return YUDI_ICC_COMMIT_ERR_INPUT;
    if (!l->recompute_generation || l->candidate_dirty || !l->topology_complete)
        return YUDI_ICC_COMMIT_ERR_STATE;

    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i) {
        const YudiPlRequestRecord *r = &l->requests[i];
        if (!r->occupied) continue;
        rc = yudi_vm_touch_node(&l->model, r->path.node_id);
        if (rc != YUDI_VM_OK) return YUDI_ICC_COMMIT_ERR_STATE;
    }

    rc = yudi_vm_batch(&l->model, bucket, tcs_wait_mask, commands, capacity,
                       count);
    if (rc != YUDI_VM_OK || !*count || *count > YUDI_ICC_COMMIT_MAX_COMMANDS)
        return YUDI_ICC_COMMIT_ERR_STATE;
    return YUDI_ICC_COMMIT_OK;
}

static int commit_plan_error(int rc)
{
    return rc == YUDI_ICC_TXN_EVIDENCE ? YUDI_ICC_COMMIT_ERR_EVIDENCE
                                       : YUDI_ICC_COMMIT_ERR_PLAN;
}

static int commit_payload_started(const YudiIccCommitResult *out)
{
    /* This is the single definition shared by partial-send, safe-reject and
     * hardware-retention decisions. sent covers SUBMITTED and UNKNOWN; the
     * explicit counters also make successful/submitted accounting auditable. */
    return out->succeeded_segments != 0 || out->submitted_segments != 0 ||
           out->sent;
}

static void commit_mark_partial(YudiIccCommitResult *out)
{
    /* segments_done is the transaction's confirmed next_segment; the number
     * of individually completed payloads is tracked separately. A lone,
     * explicitly NOT_SUBMITTED rejection has none of these conditions and
     * therefore is not a partial send. */
    out->partial_send = !out->complete && commit_payload_started(out);
    out->ledger_unsynced = 1;
}

/* Compute the single authoritative safe-reject predicate. internal_error is
 * for transaction/state/protocol exceptions: those are never deterministic
 * pre-write business rejections, even when no transport call was made. */
static void commit_update_safe_reject(YudiIccCommitResult *out,
                                      int internal_error)
{
    out->safe_reject = 0;
    if (internal_error || out->protocol_error ||
        out->generation_changed_after_send || out->cleanup_rc != 0 ||
        commit_payload_started(out))
        return;
    if (out->transport_calls == 0) {
        out->safe_reject = 1;
        return;
    }
    if (out->transport_calls == 1 &&
        out->submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED &&
        out->transport_rc == YUDI_ICC_XFER_REJECTED &&
        out->last_complete == 0)
        out->safe_reject = 1;
}

static void commit_finalize_preflight(YudiIccCommitResult *out,
                                      uint8_t failure_status)
{
    out->status = failure_status;
    commit_update_safe_reject(out, 0);
    if (out->safe_reject && out->transport_calls == 0 &&
        !commit_payload_started(out)) {
        out->status = YUDI_ICC_COMMIT_STATUS_REJECTED;
        out->retained = 0;
        out->hardware_retained = 0;
        out->partial_send = 0;
    }
}

static void commit_finalize_failure(YudiIccCommitResult *out,
                                     int internal_error)
{
    commit_mark_partial(out);
    commit_update_safe_reject(out, internal_error);
    if (out->safe_reject) {
        out->retained = 0;
        out->hardware_retained = 0;
        out->status = YUDI_ICC_COMMIT_STATUS_REJECTED;
        return;
    }
    out->retained = 1;
    out->hardware_retained = commit_payload_started(out) &&
                             out->succeeded_segments < out->segment_count;
}

int yudi_icc_commit_run(YudiProviderLedger *l, const YudiIccTxnEvidence *evidence,
                        const YudiIccCommitTransport *transport,
                        YudiPlPlatformEvidence *proof,
                        unsigned bucket, uint32_t tcs_wait_mask,
                        unsigned tcs, const YudiIccCommitConfig *config,
                        YudiIccCommitResult *out)
{
    YudiVmCmd commands[YUDI_ICC_COMMIT_MAX_COMMANDS];
    YudiIccTxnPlan plan;
    YudiIccTxnExec exec;
    YudiIccCommitConfig local;
    uint32_t timeout_us;
    unsigned count = 0, decision = 0;
    int rc;

    if (!out) return YUDI_ICC_COMMIT_ERR_INPUT;
    commit_zero(out, sizeof(*out));
    out->active_segment = -1;
    out->last_segment = -1;
    out->ledger_unsynced = 1;
    if (!l || !evidence || !transport || !transport->send_segment ||
        !proof || tcs >= 3)
        return YUDI_ICC_COMMIT_ERR_INPUT;

    if (config) {
        local.timeout_us = config->timeout_us;
        local.baseline = config->baseline;
        local.baseline_count = config->baseline_count;
    } else {
        local.timeout_us = 0;
        local.baseline = (const YudiVmCmd *)0;
        local.baseline_count = 0;
    }
    timeout_us = local.timeout_us ? local.timeout_us
                                  : YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    if (timeout_us > YUDI_ICC_COMMIT_MAX_TIMEOUT_US) {
        commit_finalize_preflight(out, YUDI_ICC_COMMIT_STATUS_FAILED);
        return YUDI_ICC_COMMIT_ERR_INPUT;
    }

    if (evidence->ledger_generation == 0 ||
        evidence->observed_generation != evidence->ledger_generation) {
        commit_finalize_preflight(out, YUDI_ICC_COMMIT_STATUS_REJECTED);
        return YUDI_ICC_COMMIT_ERR_EVIDENCE;
    }
    if (!commit_ledger_current(l, evidence->ledger_generation,
                               evidence->voter_index)) {
        commit_finalize_preflight(out, YUDI_ICC_COMMIT_STATUS_REJECTED);
        return YUDI_ICC_COMMIT_ERR_EVIDENCE;
    }

    rc = yudi_icc_commit_build(l, bucket, tcs_wait_mask, commands,
                               YUDI_ICC_COMMIT_MAX_COMMANDS, &count);
    if (rc != YUDI_ICC_COMMIT_OK) {
        commit_finalize_preflight(out, YUDI_ICC_COMMIT_STATUS_FAILED);
        return rc;
    }

    out->command_count = count;
    out->ledger_generation = l->recompute_generation;

    if (local.baseline) {
        rc = yudi_icc_txn_no_change(commands, count, local.baseline,
                                    local.baseline_count, evidence, &decision);
        if (rc != YUDI_ICC_TXN_OK) {
            commit_finalize_preflight(out, YUDI_ICC_COMMIT_STATUS_FAILED);
            return commit_plan_error(rc);
        }
        if (decision) {
            out->no_change = 1;
            out->status = YUDI_ICC_COMMIT_STATUS_NO_CHANGE;
            out->safe_reject = 1;
            out->ledger_unsynced = 1;
            return YUDI_ICC_COMMIT_OK;
        }
    }

    rc = yudi_icc_txn_plan(commands, count, evidence, &plan);
    if (rc != YUDI_ICC_TXN_OK) {
        commit_finalize_preflight(out, YUDI_ICC_COMMIT_STATUS_FAILED);
        return commit_plan_error(rc);
    }
    out->segment_count = plan.segment_count;
    out->ledger_generation = plan.ledger_generation;
    yudi_icc_txn_exec_init(&exec, &plan);

    for (;;) {
        unsigned segment = 0, submission = YUDI_ICC_SUBMISSION_UNKNOWN;
        unsigned complete = 0;
        uint32_t before_generation, after_generation;
        int transport_rc = 0, cleanup_rc = 0;

        if (exec.state == YUDI_ICC_TXN_EXEC_COMPLETE) break;
        if (exec.state == YUDI_ICC_TXN_EXEC_RETAINED) break;
        if (!commit_ledger_current(l, plan.ledger_generation,
                                   evidence->voter_index)) {
            if (out->transport_calls != 0)
                out->generation_changed_after_send = 1;
            exec.state = YUDI_ICC_TXN_EXEC_RETAINED;
            break;
        }
        before_generation = l->recompute_generation;
        rc = yudi_icc_txn_exec_next(&exec, before_generation, 1, &segment);
        if (rc != YUDI_ICC_TXN_OK) {
            out->status = YUDI_ICC_COMMIT_STATUS_PROTOCOL;
            out->protocol_error = 1;
            commit_finalize_failure(out, 1);
            return YUDI_ICC_COMMIT_ERR_STATE;
        }
        if (exec.state == YUDI_ICC_TXN_EXEC_RETAINED) break;

        out->active_segment = (int)segment;
        out->last_segment = (int)segment;
        out->submission = YUDI_ICC_SUBMISSION_UNKNOWN;
        ++out->transport_calls;
        transport_rc = transport->send_segment(
            transport->cookie, tcs, commands, &plan.segments[segment],
            timeout_us, before_generation, proof, &submission, &complete,
            &cleanup_rc);
        after_generation = l->recompute_generation;
        out->transport_rc = transport_rc;
        out->cleanup_rc = cleanup_rc;
        out->last_complete = complete;
        out->submission = (uint8_t)submission;
        if (after_generation != before_generation)
            out->generation_changed_after_send = 1;
        if (submission == YUDI_ICC_SUBMISSION_SUBMITTED) {
            ++out->submitted_segments;
            out->sent = 1;
        } else if (submission == YUDI_ICC_SUBMISSION_UNKNOWN) {
            /* Zero-initialized evidence is deliberately not "not submitted":
             * the payload may already be written or active. */
            out->sent = 1;
        } else if (submission != YUDI_ICC_SUBMISSION_NOT_SUBMITTED) {
            out->protocol_error = 1;
            out->sent = 1;
        }

        if (submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED &&
            (transport_rc != YUDI_ICC_XFER_REJECTED || complete != 0 ||
             cleanup_rc != 0))
            out->protocol_error = 1;
        if (transport_rc == YUDI_ICC_XFER_REJECTED &&
            submission != YUDI_ICC_SUBMISSION_NOT_SUBMITTED)
            out->protocol_error = 1;
        if (submission == YUDI_ICC_SUBMISSION_UNKNOWN &&
            transport_rc == 0 && complete == 1)
            out->protocol_error = 1;

        if (out->protocol_error) {
            out->status = YUDI_ICC_COMMIT_STATUS_PROTOCOL;
            /* Contradictory evidence cannot prove "nothing was written". */
            out->sent = 1;
        }
        else if (out->generation_changed_after_send)
            out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
        else if (transport_rc == YUDI_ICC_XFER_TIMEOUT)
            out->status = YUDI_ICC_COMMIT_STATUS_TIMEOUT;
        else if (transport_rc == YUDI_ICC_XFER_PENDING)
            out->status = YUDI_ICC_COMMIT_STATUS_PENDING;
        else if (transport_rc == YUDI_ICC_XFER_REJECTED)
            out->status = YUDI_ICC_COMMIT_STATUS_REJECTED;
        else if (complete != 1)
            out->status = YUDI_ICC_COMMIT_STATUS_PENDING;
        else if (transport_rc != 0 || cleanup_rc != 0)
            out->status = YUDI_ICC_COMMIT_STATUS_FAILED;

        if (out->protocol_error ||
            transport_rc != 0 || complete != 1 || cleanup_rc != 0) {
            /* Failure: leave the transaction RETAINED and never advance to
             * another segment, including when the last payload was cleanly
             * rejected before submission. A generation change is handled by
             * exec_done below after successful transport accounting. */
            exec.state = YUDI_ICC_TXN_EXEC_RETAINED;
            exec.last_transport_rc = transport_rc;
            exec.last_cleanup_rc = cleanup_rc;
            exec.completion_seen = complete;
            break;
        }
        /* The payload itself completed even if the generation changed just
         * after return. Count it as succeeded, but let exec_done withhold the
         * transaction advance when generation is stale. */
        ++out->succeeded_segments;
        rc = yudi_icc_txn_exec_done(&exec, segment, after_generation,
                                    transport_rc, complete, cleanup_rc);
        if (rc != YUDI_ICC_TXN_OK) {
            out->status = YUDI_ICC_COMMIT_STATUS_PROTOCOL;
            out->protocol_error = 1;
            commit_finalize_failure(out, 1);
            return YUDI_ICC_COMMIT_ERR_STATE;
        }
        if (exec.state == YUDI_ICC_TXN_EXEC_COMPLETE) {
            out->segments_done = exec.next_segment;
            break;
        }
        if (exec.state == YUDI_ICC_TXN_EXEC_RETAINED) break;
        /* The transaction advanced only when generation was still current. */
        out->segments_done = exec.next_segment;
    }

    if (exec.state != YUDI_ICC_TXN_EXEC_COMPLETE) {
        commit_finalize_failure(out, 0);
        return YUDI_ICC_COMMIT_ERR_RETAINED;
    }

    /* Every payload completed and was cleaned up. A ledger publication
     * failure does not imply active TCS hardware still needs retention. */
    if (!commit_ledger_current(l, plan.ledger_generation,
                               evidence->voter_index)) {
        out->complete = 1;
        out->retained = 1;
        out->hardware_retained = 0;
        out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
        out->ledger_unsynced = 1;
        return YUDI_ICC_COMMIT_ERR_COMMIT;
    }

    out->complete = 1;
    proof->completion = YUDI_PL_COMPLETION_COMPLETE;
    proof->ledger_generation = l->recompute_generation;
    proof->observed_generation = l->recompute_generation;
    proof->voter_index = evidence->voter_index;
    rc = yudi_pl_observe_commit(l, proof);
    if (rc != YUDI_PL_OK) {
        out->retained = 1;
        out->hardware_retained = 0;
        out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
        out->ledger_unsynced = 1;
        return YUDI_ICC_COMMIT_ERR_COMMIT;
    }
    out->status = YUDI_ICC_COMMIT_STATUS_COMMITTED;
    out->ledger_unsynced = 0;
    out->retained = 0;
    out->hardware_retained = 0;
    return YUDI_ICC_COMMIT_OK;
}
