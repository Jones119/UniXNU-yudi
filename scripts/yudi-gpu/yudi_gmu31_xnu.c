/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C gmu31 stage31 XNU adapter/decision core.  Freestanding: no libc, no
 * IOKit, no MMIO and no call to yudi_gmu_start_stage31(). */
#include "yudi_gmu31_xnu.h"

static void zero_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void copy_bytes(uint8_t *destination, const uint8_t *source, size_t bytes)
{
    for (size_t i = 0; i < bytes; ++i) destination[i] = source[i];
}

static int any_nonzero(const uint8_t *bytes, size_t len)
{
    for (size_t i = 0; i < len; ++i)
        if (bytes[i]) return 1;
    return 0;
}

/* Reset everything except the collector so poison state survives a re-run. */
static void reset_run_state(YudiGmu31Run *run)
{
    unsigned char *tail = (unsigned char *)run + sizeof(run->collector);
    zero_bytes(tail, sizeof(*run) - sizeof(run->collector));
}

static int session_sources_independent(const YudiGmu31Platform *platform)
{
    if (!platform->session_sources_independent) return 0;
    /* Fail closed: an independence claim requires both source ids to be
     * present and distinct. */
    if (!platform->boot_session_source || !platform->memory_session_source)
        return 0;
    if (platform->boot_session_source == platform->memory_session_source)
        return 0;
    return 1;
}

static int wrap_boot(void *cookie, uint8_t out[YUDI_GES_SESSION_BYTES],
                     uint64_t *generation)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;
    uint64_t gen = 0;
    int rc;

    if (!orig->boot_session || !out) return -1;
    rc = orig->boot_session(orig->cookie, out, &gen);
    if (rc) return rc;
    ++run->boot_session_calls;
    /* Capture only the bind-time snapshot; later reads must not overwrite the
     * expectation side. */
    if (!run->expected_session_captured) {
        copy_bytes(run->expected_session, out, YUDI_GES_SESSION_BYTES);
        run->expected_session_generation = gen;
        run->expected_session_captured = 1;
    }
    if (generation) *generation = gen;
    return 0;
}

static int wrap_sequence(void *cookie, uint64_t *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->read_sequence) return -1;
    return orig->read_sequence(orig->cookie, out);
}

static int wrap_ledger(void *cookie, YudiGesSnapshot *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->ledger_snapshot) return -1;
    return orig->ledger_snapshot(orig->cookie, out);
}

static int wrap_topology(void *cookie, YudiGesSnapshot *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->topology_snapshot) return -1;
    return orig->topology_snapshot(orig->cookie, out);
}

static int wrap_lease(void *cookie, YudiGesLease *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->lease_snapshot) return -1;
    return orig->lease_snapshot(orig->cookie, out);
}

static int wrap_commit(void *cookie, YudiGesCommit *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;
    int rc;

    if (!orig->commit_report) return -1;
    rc = orig->commit_report(orig->cookie, out);
    if (!rc && out) run->commit = *out;
    return rc;
}

static int wrap_writers(void *cookie, YudiGesWriters *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->writer_registry) return -1;
    return orig->writer_registry(orig->cookie, out);
}

static int wrap_direct(void *cookie, unsigned kind, YudiGesDirectRead *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->direct_read) return -1;
    return orig->direct_read(orig->cookie, kind, out);
}

static int wrap_firmware(void *cookie, YudiGesFirmware *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;

    if (!orig->firmware_report) return -1;
    return orig->firmware_report(orig->cookie, out);
}

/* Wrap and cache the memory_session boot token.  A failed callback or an
 * all-zero token never leaves a cached UUID; the adapter then refuses to
 * fabricate one for the record. */
static int wrap_memory(void *cookie, YudiGesMemory *out)
{
    YudiGmu31Run *run = (YudiGmu31Run *)cookie;
    const YudiGmuEvidenceSources *orig = &run->original_sources;
    int rc;

    ++run->memory_session_calls;
    run->memory_session_called = 1;
    if (!orig->memory_session || !out) {
        run->memory_session_captured = 0;
        run->memory_owned = 0;
        zero_bytes(run->memory_session, YUDI_GES_SESSION_BYTES);
        return -1;
    }
    rc = orig->memory_session(orig->cookie, out);
    if (rc) {
        run->memory_session_captured = 0;
        run->memory_owned = 0;
        zero_bytes(run->memory_session, YUDI_GES_SESSION_BYTES);
        return rc;
    }
    if (!any_nonzero(out->boot_session, YUDI_GES_SESSION_BYTES)) {
        run->memory_session_captured = 0;
        run->memory_owned = 0;
        zero_bytes(run->memory_session, YUDI_GES_SESSION_BYTES);
        return 0;
    }
    copy_bytes(run->memory_session, out->boot_session, YUDI_GES_SESSION_BYTES);
    run->memory_owned = out->owned;
    run->memory_session_captured = 1;
    return 0;
}

static void setup_wrapped_sources(YudiGmu31Run *run,
                                  const YudiGmu31Platform *platform)
{
    run->original_sources = platform->sources;
    run->wrapped_sources = platform->sources;
    run->wrapped_sources.cookie = run;
    run->wrapped_sources.boot_session = wrap_boot;
    run->wrapped_sources.read_sequence = wrap_sequence;
    run->wrapped_sources.ledger_snapshot = wrap_ledger;
    run->wrapped_sources.topology_snapshot = wrap_topology;
    run->wrapped_sources.lease_snapshot = wrap_lease;
    run->wrapped_sources.commit_report = wrap_commit;
    run->wrapped_sources.writer_registry = wrap_writers;
    run->wrapped_sources.direct_read = wrap_direct;
    run->wrapped_sources.firmware_report = wrap_firmware;
    run->wrapped_sources.memory_session = wrap_memory;
}

static uint32_t block_reason_for_collector(int rc)
{
    switch (rc) {
    case YUDI_GES_ERR_INPUT:
    case YUDI_GES_ERR_POISONED:
        return YUDI_GMU_BLOCK_ABI;
    case YUDI_GES_ERR_GENERATION:
    case YUDI_GES_ERR_SEQUENCE:
    case YUDI_GES_ERR_DIGEST:
        return YUDI_GMU_BLOCK_GENERATION;
    case YUDI_GES_ERR_WILDCARD:
    case YUDI_GES_ERR_SOURCE:
    default:
        return YUDI_GMU_BLOCK_SESSION;
    }
}

static void build_blocked_result(YudiGmu31Run *run,
                                 const YudiGmu31Platform *platform)
{
    uint32_t reason;

    zero_bytes(&run->result, sizeof(run->result));
    if (run->collector_rc != YUDI_GES_OK)
        reason = block_reason_for_collector(run->collector_rc);
    else if (run->release_check_reason != YUDI_GMU_BLOCK_NONE)
        reason = run->release_check_reason;
    else
        reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
    if (!reason) reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;

    run->result.stage = YUDI_GMU_STAGE_PREREQUISITE;
    run->result.cm3_release_attempted = 0;
    run->result.release_blocked = 1;
    run->result.release_reason = reason;

    if (run->collector.poisoned || platform->device_poisoned)
        run->release_status = YUDI_GMU_POISONED;
    else if (run->collector_rc == YUDI_GES_OK &&
             run->release_check_reason != YUDI_GMU_BLOCK_NONE &&
             run->recommended_status != YUDI_GMU_OK)
        run->release_status = run->recommended_status;
    else
        run->release_status = YUDI_GMU_PREREQUISITE;
}

YudiGmu31Decision yudi_gmu31_decide_release(
    int collector_rc, uint32_t binding_state, uint32_t release_check_reason,
    int prepare_status, unsigned prepared, uint32_t cm3_reset,
    uint32_t hfi_init, unsigned device_poisoned, unsigned collector_poisoned)
{
    if (collector_rc != YUDI_GES_OK) return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (binding_state != YUDI_GES_BINDING_BOUND)
        return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (release_check_reason != YUDI_GMU_BLOCK_NONE)
        return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (prepare_status != YUDI_GMU_OK)
        return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (!prepared) return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (cm3_reset != 1u) return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (hfi_init != 0u) return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (device_poisoned) return YUDI_GMU31_DECISION_DO_NOT_CALL;
    if (collector_poisoned) return YUDI_GMU31_DECISION_DO_NOT_CALL;
    return YUDI_GMU31_DECISION_CALL;
}

int yudi_gmu31_run(const YudiGmu31Platform *platform, YudiGmu31Run *run,
                   char *log_buffer, size_t log_capacity)
{
    if (!platform || !run || !platform->start_stage31)
        return YUDI_GMU31_ERR_INPUT;

    reset_run_state(run);
    setup_wrapped_sources(run, platform);

    run->collector_rc = yudi_ges_collector_init(&run->collector);
    if (run->collector_rc == YUDI_GES_OK)
        run->collector_rc = yudi_ges_bind(&run->collector,
                                          &run->wrapped_sources, &run->binding);
    if (run->collector_rc == YUDI_GES_OK)
        run->collector_rc = yudi_ges_collect(&run->collector,
                                             &run->wrapped_sources,
                                             &run->binding, &run->evidence);

    run->recommended_status = YUDI_GMU_PREREQUISITE;
    if (run->collector_rc == YUDI_GES_OK &&
        run->binding.state == YUDI_GES_BINDING_BOUND) {
        if (platform->release_check)
            run->release_check_reason = platform->release_check(
                &run->binding.expected, &run->evidence,
                &run->recommended_status);
        else
            run->release_check_reason = YUDI_GMU_BLOCK_ABI;
    }

    run->decision = yudi_gmu31_decide_release(
        run->collector_rc, run->binding.state, run->release_check_reason,
        platform->prepare_status, platform->prepared, platform->cm3_reset,
        platform->hfi_init, platform->device_poisoned, run->collector.poisoned);

    if (run->decision == YUDI_GMU31_DECISION_CALL) {
        zero_bytes(&run->result, sizeof(run->result));
        ++run->start_stage31_calls;
        run->release_status = platform->start_stage31(
            platform->start_cookie, &run->binding.expected, &run->evidence,
            platform->poll_count ? platform->poll_count : 100u, &run->result);
    } else {
        build_blocked_result(run, platform);
    }

    /* record.session only comes from the wrapped memory_session callback; it
     * is never copied from the bind snapshot.  Same-source or uncaptured
     * expectations force expected_session_valid=0. */
    run->record.mode = YUDI_LOG31_MODE_STAGE31;
    if (run->memory_session_captured) {
        copy_bytes(run->record.session, run->memory_session,
                   YUDI_GES_SESSION_BYTES);
        run->record.session_valid = 1;
    } else {
        zero_bytes(run->record.session, YUDI_GES_SESSION_BYTES);
        run->record.session_valid = 0;
    }
    if (run->expected_session_captured && run->memory_session_captured &&
        session_sources_independent(platform)) {
        copy_bytes(run->record.expected_session, run->expected_session,
                   YUDI_GES_SESSION_BYTES);
        run->record.expected_session_valid = 1;
    } else {
        zero_bytes(run->record.expected_session, YUDI_GES_SESSION_BYTES);
        run->record.expected_session_valid = 0;
    }
    run->record.binding = run->binding.state == YUDI_GES_BINDING_BOUND
                              ? &run->binding
                              : NULL;
    run->record.expected = run->binding.state == YUDI_GES_BINDING_BOUND
                               ? &run->binding.expected
                               : NULL;
    run->record.evidence = run->collector_rc == YUDI_GES_OK
                               ? &run->evidence
                               : NULL;
    run->record.commit = run->collector_rc == YUDI_GES_OK
                             ? &run->commit
                             : NULL;
    run->record.preflight_valid = 1;
    run->record.cm3_reset = platform->cm3_reset;
    run->record.hfi_ctrl_init = platform->hfi_init;
    run->record.result = &run->result;
    run->record.status = run->release_status;
    run->record.poisoned =
        (platform->device_poisoned || run->collector.poisoned) ? 1u : 0u;
    run->record.fw_ready =
        (run->decision == YUDI_GMU31_DECISION_CALL &&
         run->release_status == YUDI_GMU_OK)
            ? 1u
            : 0u;
    run->record.hfi_ready = 0;
    run->record.hfi_status_valid = 0;
    run->record.poison_detail_valid =
        run->binding.state == YUDI_GES_BINDING_BOUND ? 1u : 0u;
    run->record.device_poisoned = platform->device_poisoned ? 1u : 0u;
    run->record.collector_poisoned = run->collector.poisoned ? 1u : 0u;
    run->record.collector_poison_reason =
        run->collector.poisoned ? run->collector.poison_reason : 0;
    run->record.tcs_index = run->binding.state == YUDI_GES_BINDING_BOUND
                                ? run->binding.tcs_index
                                : 0u;

    run->emit_rc = yudi_gmu_log31_emit(&run->record, log_buffer, log_capacity,
                                       &run->log_len);

    if (run->collector_rc != YUDI_GES_OK) return YUDI_GMU31_ERR_COLLECTOR;
    if (run->decision != YUDI_GMU31_DECISION_CALL) return YUDI_GMU31_ERR_BLOCKED;
    if (run->release_status != YUDI_GMU_OK) return YUDI_GMU31_ERR_START;
    if (run->emit_rc != YUDI_LOG31_OK) return YUDI_GMU31_ERR_EMIT;
    return YUDI_GMU31_OK;
}
