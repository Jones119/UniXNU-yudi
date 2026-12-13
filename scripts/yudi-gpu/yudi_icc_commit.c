/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_commit.h"

static void commit_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

/* Live ledger gate. Caller-supplied evidence is necessary but not sufficient:
 * the ledger must still be the same published candidate. */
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

    /* qcom_icc_pre_aggregate() marks every node reached by this update. Only
     * these nodes select BCMs into the AMC commit list. */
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

    if (!l || !evidence || !transport || !transport->send_segment ||
        !proof || !out || tcs >= 3)
        return YUDI_ICC_COMMIT_ERR_INPUT;
    commit_zero(out, sizeof(*out));

    if (config) {
        local.timeout_us = config->timeout_us;
        local.baseline = config->baseline;
        local.baseline_count = config->baseline_count;
    } else {
        local.timeout_us = 0;
        local.baseline = (void *)0;
        local.baseline_count = 0;
    }
    timeout_us = local.timeout_us ? local.timeout_us
                                  : YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    if (timeout_us > YUDI_ICC_COMMIT_MAX_TIMEOUT_US)
        return YUDI_ICC_COMMIT_ERR_INPUT;

    if (evidence->ledger_generation == 0 ||
        evidence->observed_generation != evidence->ledger_generation)
        return YUDI_ICC_COMMIT_ERR_EVIDENCE;
    if (!commit_ledger_current(l, evidence->ledger_generation,
                               evidence->voter_index))
        return YUDI_ICC_COMMIT_ERR_EVIDENCE;

    rc = yudi_icc_commit_build(l, bucket, tcs_wait_mask, commands,
                               YUDI_ICC_COMMIT_MAX_COMMANDS, &count);
    if (rc != YUDI_ICC_COMMIT_OK) return rc;

    out->command_count = count;
    out->ledger_generation = l->recompute_generation;

    if (local.baseline) {
        rc = yudi_icc_txn_no_change(commands, count, local.baseline,
                                    local.baseline_count, evidence, &decision);
        if (rc != YUDI_ICC_TXN_OK) return commit_plan_error(rc);
        if (decision) {
            out->no_change = 1;
            return YUDI_ICC_COMMIT_OK;
        }
    }

    rc = yudi_icc_txn_plan(commands, count, evidence, &plan);
    if (rc != YUDI_ICC_TXN_OK) return commit_plan_error(rc);
    out->segment_count = plan.segment_count;
    out->ledger_generation = plan.ledger_generation;
    yudi_icc_txn_exec_init(&exec, &plan);

    for (;;) {
        unsigned segment = 0, complete = 0;
        int transport_rc = 0, cleanup_rc = 0;

        if (!commit_ledger_current(l, plan.ledger_generation,
                                   evidence->voter_index)) {
            exec.state = YUDI_ICC_TXN_EXEC_RETAINED;
            break;
        }
        rc = yudi_icc_txn_exec_next(&exec, l->recompute_generation, 1,
                                    &segment);
        if (rc != YUDI_ICC_TXN_OK) return YUDI_ICC_COMMIT_ERR_STATE;
        if (exec.state == YUDI_ICC_TXN_EXEC_RETAINED ||
            exec.state == YUDI_ICC_TXN_EXEC_COMPLETE)
            break;

        out->sent = 1;
        transport_rc = transport->send_segment(
            transport->cookie, tcs, commands, &plan.segments[segment],
            timeout_us, l->recompute_generation, proof, &complete,
            &cleanup_rc);
        out->transport_rc = transport_rc;
        out->cleanup_rc = cleanup_rc;
        if (transport_rc == YUDI_GMU_DDR_TIMEOUT)
            out->status = YUDI_ICC_COMMIT_STATUS_TIMEOUT;
        else if (transport_rc == YUDI_GMU_DDR_PENDING)
            out->status = YUDI_ICC_COMMIT_STATUS_PENDING;
        else if (transport_rc != 0)
            out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
        else if (complete != 1)
            out->status = YUDI_ICC_COMMIT_STATUS_PENDING;
        else if (cleanup_rc != 0)
            out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
        rc = yudi_icc_txn_exec_done(&exec, segment, l->recompute_generation,
                                    transport_rc, complete, cleanup_rc);
        if (rc != YUDI_ICC_TXN_OK) return YUDI_ICC_COMMIT_ERR_STATE;
        out->segments_done = exec.next_segment;
        if (exec.state == YUDI_ICC_TXN_EXEC_RETAINED ||
            exec.state == YUDI_ICC_TXN_EXEC_COMPLETE)
            break;
    }

    if (exec.state != YUDI_ICC_TXN_EXEC_COMPLETE) {
        out->retained = 1;
        return YUDI_ICC_COMMIT_ERR_RETAINED;
    }
    /* The transport proved every payload, but the ledger must still describe
     * the same published candidate before this completion can be recorded. */
    if (!commit_ledger_current(l, plan.ledger_generation,
                               evidence->voter_index)) {
        out->complete = 1;
        out->retained = 1;
        out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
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
        out->status = YUDI_ICC_COMMIT_STATUS_FAILED;
        return YUDI_ICC_COMMIT_ERR_COMMIT;
    }
    out->status = YUDI_ICC_COMMIT_STATUS_COMMITTED;
    return YUDI_ICC_COMMIT_OK;
}

void yudi_icc_commit_binding_init(YudiIccCommitBinding *binding)
{
    if (binding) commit_zero(binding, sizeof(*binding));
}

static const YudiPlRequestRecord *binding_request(
    const YudiProviderLedger *l, uint32_t client_id, uint32_t node_id)
{
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i) {
        const YudiPlRequestRecord *r = &l->requests[i];
        if (r->occupied && r->client_id == client_id &&
            r->path.node_id == node_id)
            return r;
    }
    return (void *)0;
}

int yudi_icc_commit_ddr(void *cookie, uint32_t ib_kbps)
{
    YudiIccCommitBinding *binding = (YudiIccCommitBinding *)cookie;
    YudiIccCommitConfig config;
    YudiIccCommitResult result;
    const YudiPlRequestRecord *request;
    int rc;

    if (!binding) return YUDI_ICC_COMMIT_ERR_INPUT;
    binding->last_error = YUDI_ICC_COMMIT_ERR_INPUT;
    binding->last_transport_rc = 0;
    binding->last_cleanup_rc = 0;
    binding->last_status = YUDI_ICC_COMMIT_STATUS_NONE;

    if (!binding->ledger || !binding->transport.send_segment || !ib_kbps)
        return YUDI_ICC_COMMIT_ERR_INPUT;

    request = binding_request(binding->ledger, binding->client_id,
                              binding->node_id);
    if (!request || !request->active) {
        binding->last_error = YUDI_ICC_COMMIT_ERR_EVIDENCE;
        return YUDI_ICC_COMMIT_ERR_EVIDENCE;
    }
    /* The GMU passes the stock first-boot IB. It must match a request that was
     * already observed from the client census; this adapter never creates or
     * rewrites a request from the IB value alone. */
    if (request->peak_kbps != ib_kbps) {
        binding->last_error = YUDI_ICC_COMMIT_ERR_EVIDENCE;
        return YUDI_ICC_COMMIT_ERR_EVIDENCE;
    }

    config.timeout_us = binding->timeout_us;
    config.baseline = binding->baseline;
    config.baseline_count = binding->baseline_count;
    rc = yudi_icc_commit_run(binding->ledger, &binding->evidence,
                             &binding->transport, &binding->proof,
                             binding->bucket, binding->tcs_wait_mask,
                             binding->tcs, &config, &result);
    binding->last_error = rc;
    binding->last_transport_rc = result.transport_rc;
    binding->last_cleanup_rc = result.cleanup_rc;
    binding->last_status = result.status;

    if (rc == YUDI_ICC_COMMIT_OK) {
        /* The GMU release requires a proven write; a skipped no-change batch
         * or any unproven completion is reported as pending, never as 0. */
        if (result.no_change || !result.sent || !result.complete ||
            result.retained) {
            binding->last_error = YUDI_ICC_COMMIT_ERR_EVIDENCE;
            binding->last_status = result.no_change
                                       ? YUDI_ICC_COMMIT_STATUS_NONE
                                       : YUDI_ICC_COMMIT_STATUS_PENDING;
            return YUDI_GMU_DDR_PENDING;
        }
        binding->last_status = YUDI_ICC_COMMIT_STATUS_COMMITTED;
        return YUDI_GMU_DDR_COMMITTED;
    }
    /* Preserve S1's 1/2 convention for unproven completion and timeout; every
     * other failure keeps the fine-grained negative ICC code. */
    if (result.status == YUDI_ICC_COMMIT_STATUS_TIMEOUT)
        return YUDI_GMU_DDR_TIMEOUT;
    if (result.status == YUDI_ICC_COMMIT_STATUS_PENDING)
        return YUDI_GMU_DDR_PENDING;
    return rc;
}
