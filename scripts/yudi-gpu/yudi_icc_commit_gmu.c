/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_commit_gmu.h"

static void binding_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

void yudi_icc_commit_binding_init(YudiIccCommitBinding *binding)
{
    if (binding) binding_zero(binding, sizeof(*binding));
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
    return (const YudiPlRequestRecord *)0;
}

static int ddr_reject(YudiIccCommitBinding *binding, int detailed)
{
    binding->last_error = detailed;
    binding->last_status = YUDI_ICC_COMMIT_STATUS_REJECTED;
    binding->last_result.status = YUDI_ICC_COMMIT_STATUS_REJECTED;
    binding->last_result.safe_reject = 1;
    binding->last_result.ledger_unsynced = 1;
    binding->last_result.partial_send = 0;
    binding->last_result.retained = 0;
    binding->last_result.hardware_retained = 0;
    return YUDI_GMU_DDR_REJECTED;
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
    binding_zero(&binding->last_result, sizeof(binding->last_result));
    binding->last_result.active_segment = -1;
    binding->last_result.last_segment = -1;
    binding->last_result.ledger_unsynced = 1;

    if (!binding->ledger || !binding->transport.send_segment || !ib_kbps)
        return ddr_reject(binding, YUDI_ICC_COMMIT_ERR_INPUT);

    request = binding_request(binding->ledger, binding->client_id,
                              binding->node_id);
    if (!request || !request->active)
        return ddr_reject(binding, YUDI_ICC_COMMIT_ERR_EVIDENCE);
    if (request->peak_kbps != ib_kbps)
        return ddr_reject(binding, YUDI_ICC_COMMIT_ERR_EVIDENCE);

    config.timeout_us = binding->timeout_us;
    config.baseline = binding->baseline;
    config.baseline_count = binding->baseline_count;
    rc = yudi_icc_commit_run(binding->ledger, &binding->evidence,
                             &binding->transport, &binding->proof,
                             binding->bucket, binding->tcs_wait_mask,
                             binding->tcs, &config, &result);
    binding->last_result = result;
    binding->last_error = rc;
    binding->last_transport_rc = result.transport_rc;
    binding->last_cleanup_rc = result.cleanup_rc;
    binding->last_status = result.status;

    if (rc == YUDI_ICC_COMMIT_OK && result.no_change)
        return YUDI_GMU_DDR_REJECTED;
    if (rc == YUDI_ICC_COMMIT_OK && result.complete && !result.retained &&
        !result.ledger_unsynced)
        return YUDI_GMU_DDR_COMMITTED;

    /* The core's finalize predicate is authoritative. Do not duplicate
     * partial/sent counters here, which can drift from its meaning. */
    if (result.safe_reject && !result.retained &&
        !result.hardware_retained && !result.protocol_error)
        return YUDI_GMU_DDR_REJECTED;

    if (result.status == YUDI_ICC_COMMIT_STATUS_TIMEOUT)
        return YUDI_GMU_DDR_TIMEOUT;
    if (result.status == YUDI_ICC_COMMIT_STATUS_PENDING ||
        result.status == YUDI_ICC_COMMIT_STATUS_PROTOCOL)
        return YUDI_GMU_DDR_PENDING;
    return rc;
}
