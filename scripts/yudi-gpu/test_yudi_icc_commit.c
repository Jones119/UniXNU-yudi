/* Host tests for gated ICC/RSC aggregate commit orchestration and the GMU
 * ddr_commit adapter. No MMIO, RPMh or hardware is touched. */
#include "yudi_icc_commit_gmu.h"
#include "yudi_gmu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { NODE_A = 565, NODE_B = 566 };

static const uint8_t boot_session[16] = {
    0x22, 0x74, 0x3c, 0x62, 0x49, 0x6d, 0x49, 0x57,
    0x84, 0xf7, 0x9f, 0x51, 0xa1, 0xd5, 0xb2, 0x00
};

static void fixture(YudiProviderLedger *l)
{
    uint32_t a[1] = {NODE_A};
    uint32_t b[1] = {NODE_B};
    YudiPlClient client;
    YudiPlPath path_a = {21, 512, NODE_A};
    YudiPlPath path_b = {21, 512, NODE_B};
    YudiPlRequest request = {1, 120000, 781250, 1};
    YudiPlAggregate aggregate;

    assert(yudi_pl_init(l) == 0);
    assert(yudi_pl_add_node(l, NODE_A, 4, 16, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_add_node(l, NODE_B, 4, 4, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_bind_voter(l, 0) == 0);
    assert(yudi_pl_add_bcm_scaled(l, "SH0", 0x50004, 4200000, 64, 1, 1000,
                                  0, 0, 0, 0, a, 1) == 0);
    assert(yudi_pl_add_bcm_scaled(l, "MC0", 0x50008, 1000, 4, 2, 1000,
                                  0, 0, 0, 0, b, 1) == 0);
    assert(yudi_pl_add_bcm_scaled(l, "ACV", 0x5000c, 1000, 4, 3, 1000,
                                  8, 0, 0, 0, b, 1) == 0);
    assert(yudi_pl_set_topology_complete(l, 1) == 0);
    assert(yudi_pl_bind_session(l, boot_session) == 0);

    memset(&client, 0, sizeof(client));
    client.client_id = 0;
    client.dev_name = "gpu0";
    client.tag = YUDI_PL_TAG_AMC;
    client.voter_index = 0;
    assert(yudi_pl_add_client(l, &client) == 0);
    assert(yudi_pl_request(l, 0, &path_a, &request) == 0);
    assert(yudi_pl_request(l, 0, &path_b, &request) == 0);

    for (unsigned i = 0; i < l->num_nodes; ++i) {
        uint32_t sequence = l->last_evidence_sequence + 1;
        assert(sequence != 0);
        assert(yudi_pl_set_observed_floor(l, l->nodes[i].node_id,
                                          0, 0, sequence) == 0);
        assert(yudi_pl_floor_runtime_observed(l, l->nodes[i].node_id, 1) == 0);
    }
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &aggregate) == 0);
    assert(aggregate.recompute_generation == 1);
    assert(aggregate.current_shared_aggregate == 1);
}

static YudiIccTxnEvidence make_evidence(const YudiProviderLedger *l)
{
    YudiIccTxnEvidence e;

    memset(&e, 0, sizeof(e));
    e.voter_index = 0;
    e.ledger_generation = l->recompute_generation;
    e.observed_generation = e.ledger_generation;
    e.topology_complete = 1;
    e.all_clients_current = 1;
    e.ledger_recomputed = 1;
    e.ownership_current = 1;
    e.unified_lock_held = 1;
    e.cross_voter_order_valid = 1;
    e.tcs_wait = 1;
    return e;
}

typedef struct {
    YudiProviderLedger *ledger;
    unsigned calls, complete_value, expected_tcs;
    unsigned submission;
    uint32_t expected_timeout;
    int transport_rc, cleanup_rc;
    int bump_generation, add_request;
    int bump_after_segment;
    int reject_after_first;
    int fail_second;
    int second_rc, second_complete, second_cleanup, second_submission;
    unsigned seen_segments[YUDI_ICC_TXN_MAX_SEGMENTS];
} Fake;

static int fake_send(void *cookie, unsigned tcs, const YudiVmCmd *commands,
                     const YudiIccTxnSegment *segment, uint32_t timeout_us,
                     uint32_t observed_generation,
                     YudiPlPlatformEvidence *proof, unsigned *submission,
                     unsigned *complete, int *cleanup_rc)
{
    Fake *f = cookie;
    unsigned i;
    unsigned call = f->calls;

    ++f->calls;
    if (segment->first_command < YUDI_ICC_TXN_MAX_SEGMENTS)
        f->seen_segments[segment->first_command] = f->calls;
    assert(tcs == f->expected_tcs);
    assert(timeout_us == f->expected_timeout);
    assert(observed_generation == f->ledger->recompute_generation);
    assert(segment->command_count > 0);
    assert(segment->first_command + segment->command_count <=
           YUDI_ICC_COMMIT_MAX_COMMANDS);
    for (i = 0; i < segment->command_count; ++i) {
        const YudiVmCmd *c = &commands[segment->first_command + i];
        assert(c->address != 0);
        assert(c->voter_index == 0);
    }

    memcpy(proof->boot_session, boot_session, sizeof(boot_session));
    proof->read_sequence = f->ledger->last_evidence_sequence + 1;
    proof->rsc_generation = 77;
    proof->rsc_generation_valid = 1;
    proof->ownership_current = 1;
    proof->unified_lock_held = 1;
    proof->cross_voter_order_valid = 1;
    proof->freshness = YUDI_PL_FRESH_CURRENT;
    *submission = f->submission;
    *complete = f->complete_value;
    *cleanup_rc = f->cleanup_rc;

    if (f->fail_second && call == 1) {
        f->transport_rc = f->second_rc;
        f->complete_value = f->second_complete;
        f->cleanup_rc = f->second_cleanup;
        *submission = f->second_submission
                          ? f->second_submission
                          : YUDI_ICC_SUBMISSION_UNKNOWN;
        *complete = f->second_complete;
        *cleanup_rc = f->second_cleanup;
    }
    if (f->bump_after_segment >= 0 &&
        f->bump_after_segment == (int)segment->first_command)
        ++f->ledger->recompute_generation;
    if (f->add_request) {
        YudiPlPath path = {21, 512, NODE_A};
        YudiPlRequest request = {2, 1, 1, 1};
        assert(yudi_pl_request(f->ledger, 0, &path, &request) == 0);
    }
    if (f->bump_generation) ++f->ledger->recompute_generation;
    return f->transport_rc;
}

static Fake make_fake(YudiProviderLedger *l)
{
    Fake f;

    memset(&f, 0, sizeof(f));
    f.ledger = l;
    f.complete_value = 1;
    f.submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    f.expected_tcs = 0;
    f.expected_timeout = YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    f.bump_after_segment = -1;
    return f;
}

/* Minimal MMIO fake for the real yudi_gmu_start() path. Only the windows used
 * by prepare/start are modeled: GMU, GPU and CX_MISC. */
#define ICC_GMU_WORDS 0x30000u
#define ICC_GPU_WORDS 0x4000u
#define ICC_SMALL_WORDS 0x100u

typedef struct {
    uint32_t gmu[ICC_GMU_WORDS];
    uint32_t gpu[ICC_GPU_WORDS];
    uint32_t cx[ICC_SMALL_WORDS];
    unsigned writes, ddr_calls, release_after_ddr;
    uint32_t last_ib;
    int fw_ready;
    YudiIccCommitBinding binding;
} GmuFake;

static int gmu_bounds(unsigned window, uint32_t reg)
{
    switch (window) {
    case YUDI_GMU_WINDOW_GMU: return reg < ICC_GMU_WORDS;
    case YUDI_GMU_WINDOW_GPU: return reg < ICC_GPU_WORDS;
    case YUDI_GMU_WINDOW_CX_MISC: return reg < ICC_SMALL_WORDS;
    default: return 0;
    }
}

static int gmu_write(void *cookie, unsigned window, uint32_t reg,
                     uint32_t value)
{
    GmuFake *g = cookie;

    if (!gmu_bounds(window, reg)) return -1;
    if (window == YUDI_GMU_WINDOW_GMU)
        g->gmu[reg] = value;
    else if (window == YUDI_GMU_WINDOW_GPU)
        g->gpu[reg] = value;
    else
        g->cx[reg] = value;
    ++g->writes;
    if (window == YUDI_GMU_WINDOW_GMU &&
        reg == YUDI_GMU_CM3_SYSRESET && value == 0) {
        if (g->ddr_calls) ++g->release_after_ddr;
        if (g->fw_ready) g->gmu[YUDI_GMU_CM3_FW_INIT_RESULT] = 0x100;
    }
    if (window == YUDI_GMU_WINDOW_GMU &&
        reg == YUDI_GMU_HFI_CTRL_INIT && value == 1 && g->fw_ready)
        g->gmu[YUDI_GMU_HFI_CTRL_STATUS] = 1;
    return 0;
}

static int gmu_read(void *cookie, unsigned window, uint32_t reg,
                    uint32_t *value)
{
    GmuFake *g = cookie;

    if (!value || !gmu_bounds(window, reg)) return -1;
    if (window == YUDI_GMU_WINDOW_GMU)
        *value = g->gmu[reg];
    else if (window == YUDI_GMU_WINDOW_GPU)
        *value = g->gpu[reg];
    else
        *value = g->cx[reg];
    return 0;
}

static int gmu_barrier(void *cookie) { (void)cookie; return 0; }
static void gmu_wait(void *cookie, unsigned us)
{
    (void)cookie;
    (void)us;
}
static int gmu_load(void *cookie, unsigned region, uint32_t address,
                    const void *data, size_t bytes)
{
    (void)cookie;
    (void)region;
    (void)address;
    (void)data;
    (void)bytes;
    return 0;
}
static int gmu_prealloc(void *cookie, unsigned region, uint32_t address,
                        uint32_t bytes, unsigned persistent)
{
    (void)cookie;
    (void)region;
    (void)address;
    (void)bytes;
    (void)persistent;
    return 0;
}

static int gmu_ddr(void *cookie, uint32_t ib_kbps)
{
    GmuFake *g = cookie;

    ++g->ddr_calls;
    g->last_ib = ib_kbps;
    return yudi_icc_commit_ddr(&g->binding, ib_kbps);
}

static void test_commit_success_records_platform_generation(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    transport.send_segment = fake_send;
    transport.cookie = &fake;
    memset(&result, 0xA5, sizeof(result));

    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) == YUDI_ICC_COMMIT_OK);
    assert(fake.calls == 1);
    assert(result.command_count == 3);
    assert(result.segment_count == 1 && result.segments_done == 1);
    assert(result.sent == 1 && result.complete == 1);
    assert(result.retained == 0 && result.no_change == 0);
    assert(result.ledger_generation == 1);
    assert(l->synced_generation == 1);
    assert(l->rsc_generation == 77 && l->rsc_generation_valid == 1);
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        if (l->requests[i].occupied) assert(l->requests[i].synced == 1);
    free(l);
}

static void test_closed_evidence_never_calls_transport(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    evidence.all_clients_current = 0;
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    transport.send_segment = fake_send;
    transport.cookie = &fake;

    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_EVIDENCE);
    assert(fake.calls == 0);
    assert(l->synced_generation == 0);
    assert(result.sent == 0);

    /* A live ledger mutation after recompute must also block before sending. */
    {
        YudiPlPath path = {21, 512, NODE_A};
        YudiPlRequest request = {2, 1, 1, 1};
        evidence = make_evidence(l);
        assert(yudi_pl_request(l, 0, &path, &request) == 0);
        assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                                   NULL, &result) ==
               YUDI_ICC_COMMIT_ERR_EVIDENCE);
        assert(fake.calls == 0);
    }
    free(l);
}

static void test_timeout_is_bounded_before_transport(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiIccCommitConfig config;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    transport.send_segment = fake_send;
    transport.cookie = &fake;

    config.timeout_us = YUDI_ICC_COMMIT_MAX_TIMEOUT_US + 1;
    config.baseline = NULL;
    config.baseline_count = 0;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               &config, &result) ==
           YUDI_ICC_COMMIT_ERR_INPUT);
    assert(fake.calls == 0);
    free(l);
}

static void test_unproven_completion_or_cleanup_is_retained(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    transport.send_segment = fake_send;
    transport.cookie = &fake;

    /* complete=2 is "unknown" in the stock contract and is not success. */
    fake.complete_value = 2;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(fake.calls == 1);
    assert(result.retained == 1 && result.complete == 0);
    assert(l->synced_generation == 0);

    /* Nonzero cleanup also blocks the ledger advance. */
    fake = make_fake(l);
    fake.cleanup_rc = 1;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.cleanup_rc == 1);
    assert(l->synced_generation == 0);

    /* A transport failure is retained even when complete=1. */
    fake = make_fake(l);
    fake.transport_rc = -9;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.transport_rc == -9);
    assert(l->synced_generation == 0);
    free(l);
}

static void test_generation_change_during_payload_is_retained(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    fake.bump_generation = 1;
    transport.send_segment = fake_send;
    transport.cookie = &fake;

    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.retained == 1 && result.sent == 1);
    assert(l->synced_generation == 0);
    free(l);
}

static void test_request_change_after_write_blocks_publication(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    fake.add_request = 1;
    transport.send_segment = fake_send;
    transport.cookie = &fake;

    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_COMMIT);
    assert(fake.calls == 1);
    assert(result.complete == 1 && result.retained == 1);
    assert(l->synced_generation == 0);
    assert(l->rsc_generation_valid == 0);
    free(l);
}

static void test_no_change_requires_exact_baseline_and_freshness(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiIccCommitConfig config;
    YudiPlPlatformEvidence proof;
    YudiVmCmd baseline[YUDI_ICC_COMMIT_MAX_COMMANDS];
    unsigned count = 0;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    assert(yudi_icc_commit_build(l, 0, 1u, baseline,
                                 YUDI_ICC_COMMIT_MAX_COMMANDS, &count) ==
           YUDI_ICC_COMMIT_OK);
    assert(count == 3);

    evidence.baseline_confirmed = 1;
    evidence.baseline_generation = evidence.ledger_generation;
    evidence.rsc_freshness_confirmed = 1;
    config.timeout_us = 0;
    config.baseline = baseline;
    config.baseline_count = count;
    memset(&proof, 0, sizeof(proof));
    fake = make_fake(l);
    transport.send_segment = fake_send;
    transport.cookie = &fake;

    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               &config, &result) == YUDI_ICC_COMMIT_OK);
    assert(result.no_change == 1 && result.sent == 0);
    assert(fake.calls == 0);
    assert(l->synced_generation == 0);

    /* Without separate freshness confirmation the same commands must commit. */
    evidence.rsc_freshness_confirmed = 0;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               &config, &result) == YUDI_ICC_COMMIT_OK);
    assert(result.no_change == 0 && result.sent == 1);
    assert(fake.calls == 1);
    free(l);
}

static void test_ddr_adapter_binds_ib_and_requires_proven_commit(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    YudiGmuOps ops;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    yudi_icc_commit_binding_init(&binding);
    binding.ledger = l;
    binding.evidence = make_evidence(l);
    binding.client_id = 0;
    binding.node_id = NODE_A;
    binding.bucket = YUDI_VM_BUCKET_AMC;
    binding.tcs = 0;
    binding.tcs_wait_mask = 1u;
    fake = make_fake(l);
    binding.transport.send_segment = fake_send;
    binding.transport.cookie = &fake;

    /* The adapter must keep the existing GMU function-pointer contract. */
    memset(&ops, 0, sizeof(ops));
    ops.ddr_commit = yudi_icc_commit_ddr;

    assert(ops.ddr_commit(&binding, 781250) == 0);
    assert(fake.calls == 1);
    assert(l->synced_generation == 1);

    /* A mismatch between the handed IB and the observed request is refused
     * before any transport call. */
    assert(ops.ddr_commit(&binding, 781249) == YUDI_GMU_DDR_REJECTED);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_EVIDENCE);
    assert(binding.last_result.safe_reject == 1);
    assert(fake.calls == 1);
    free(l);
}

static void test_ddr_adapter_refuses_inactive_request(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    YudiPlPath path = {21, 512, NODE_A};
    YudiPlRequest request = {2, 0, 0, 0};
    Fake fake;

    assert(l != NULL);
    fixture(l);
    assert(yudi_pl_request(l, 0, &path, &request) == 0);
    yudi_icc_commit_binding_init(&binding);
    binding.ledger = l;
    binding.evidence = make_evidence(l);
    binding.client_id = 0;
    binding.node_id = NODE_A;
    binding.tcs = 0;
    fake = make_fake(l);
    binding.transport.send_segment = fake_send;
    binding.transport.cookie = &fake;

    assert(yudi_icc_commit_ddr(&binding, 781250) ==
           YUDI_GMU_DDR_REJECTED);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_EVIDENCE);
    assert(fake.calls == 0);
    free(l);
}

static void test_transport_timeout_and_pending_are_classified(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));

    fake = make_fake(l);
    fake.transport_rc = YUDI_GMU_DDR_TIMEOUT;
    fake.complete_value = 0;
    transport.send_segment = fake_send;
    transport.cookie = &fake;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_TIMEOUT);
    assert(result.transport_rc == YUDI_GMU_DDR_TIMEOUT);
    assert(result.retained == 1 && l->synced_generation == 0);

    fake = make_fake(l);
    fake.transport_rc = YUDI_GMU_DDR_PENDING;
    fake.complete_value = 0;
    transport.cookie = &fake;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_PENDING);
    assert(result.transport_rc == YUDI_GMU_DDR_PENDING);

    fake = make_fake(l);
    fake.transport_rc = -5;
    transport.cookie = &fake;
    assert(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0,
                               NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_FAILED);
    assert(result.transport_rc == -5);
    free(l);
}

static void test_ddr_forwards_timeout_and_pending(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    yudi_icc_commit_binding_init(&binding);
    binding.ledger = l;
    binding.evidence = make_evidence(l);
    binding.client_id = 0;
    binding.node_id = NODE_A;
    binding.bucket = YUDI_VM_BUCKET_AMC;
    binding.tcs = 0;
    binding.tcs_wait_mask = 1u;

    fake = make_fake(l);
    fake.transport_rc = YUDI_GMU_DDR_TIMEOUT;
    fake.complete_value = 0;
    binding.transport.send_segment = fake_send;
    binding.transport.cookie = &fake;
    assert(yudi_icc_commit_ddr(&binding, 781250) == YUDI_GMU_DDR_TIMEOUT);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_TIMEOUT);
    assert(binding.last_transport_rc == YUDI_GMU_DDR_TIMEOUT);
    assert(l->synced_generation == 0);
    assert(fake.calls == 1);

    fake = make_fake(l);
    fake.transport_rc = YUDI_GMU_DDR_PENDING;
    fake.complete_value = 0;
    binding.transport.cookie = &fake;
    assert(yudi_icc_commit_ddr(&binding, 781250) == YUDI_GMU_DDR_PENDING);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_PENDING);

    /* A hard transport failure keeps the fine-grained negative ICC code. */
    fake = make_fake(l);
    fake.transport_rc = -5;
    binding.transport.cookie = &fake;
    assert(yudi_icc_commit_ddr(&binding, 781250) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_FAILED);
    assert(binding.last_transport_rc == -5);
    assert(l->synced_generation == 0);
    free(l);
}

static void test_gmu_treats_icc_timeout_as_timeout_and_keeps_cm3_reset(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    GmuFake *g = calloc(1, sizeof(*g));
    YudiGmuDevice device;
    YudiGmuResult result;
    YudiGmuOps ops;
    YudiGmuConfig config;
    Fake transport;

    assert(l != NULL && g != NULL);
    fixture(l);
    memset(&transport, 0, sizeof(transport));
    transport.ledger = l;
    transport.complete_value = 0;
    transport.submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    transport.transport_rc = YUDI_GMU_DDR_TIMEOUT;
    transport.expected_timeout = YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    transport.bump_after_segment = -1;

    g->fw_ready = 1;
    g->gmu[YUDI_GMU_CM3_SYSRESET] = 1;
    g->binding.ledger = l;
    g->binding.evidence = make_evidence(l);
    g->binding.client_id = 0;
    g->binding.node_id = NODE_A;
    g->binding.bucket = YUDI_VM_BUCKET_AMC;
    g->binding.tcs = 0;
    g->binding.tcs_wait_mask = 1u;
    g->binding.transport.send_segment = fake_send;
    g->binding.transport.cookie = &transport;

    memset(&ops, 0, sizeof(ops));
    ops.cookie = g;
    ops.read32 = gmu_read;
    ops.write32 = gmu_write;
    ops.barrier = gmu_barrier;
    ops.ddr_commit = gmu_ddr;
    ops.wait_us = gmu_wait;
    ops.load_block = gmu_load;
    ops.prealloc_block = gmu_prealloc;

    memset(&config, 0, sizeof(config));
    config.hfi_table_iova = 0x60100000;
    config.log_iova = 0x60104000;
    config.chipid = 0x7030002;
    config.prerequisites_ready = 1;
    config.poll_count = 10;

    yudi_gmu_init(&device);
    device.firmware_loaded = 1;
    assert(yudi_gmu_prepare(&device, &ops, &config, &result) == YUDI_GMU_OK);
    assert(yudi_gmu_start(&device, &ops, 781250, 10, &result) ==
           YUDI_GMU_TIMEOUT);
    assert(g->ddr_calls == 1 && g->last_ib == 781250);
    assert(transport.calls == 1);
    assert(device.poisoned == 1);
    assert(device.fw_ready == 0);
    assert(g->release_after_ddr == 0);
    assert(g->gmu[YUDI_GMU_CM3_SYSRESET] == 1);
    assert(g->gmu[YUDI_GMU_HFI_CTRL_INIT] == 0);
    assert(result.stage == YUDI_GMU_STAGE_PREREQUISITE);
    assert(result.ddr_commit_called == 1);
    assert(result.ddr_commit_result == YUDI_GMU_DDR_TIMEOUT);
    assert(g->binding.last_error == YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(g->binding.last_status == YUDI_ICC_COMMIT_STATUS_TIMEOUT);
    free(g);
    free(l);
}

static void test_gmu_no_change_rejection_does_not_poison(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    GmuFake *g = calloc(1, sizeof(*g));
    YudiGmuDevice device;
    YudiGmuResult result;
    YudiGmuOps ops;
    YudiGmuConfig config;
    YudiVmCmd baseline[YUDI_ICC_COMMIT_MAX_COMMANDS];
    unsigned count = 0;
    Fake transport;

    assert(l != NULL && g != NULL);
    fixture(l);
    assert(yudi_icc_commit_build(l, 0, 1u, baseline,
                                 YUDI_ICC_COMMIT_MAX_COMMANDS, &count) == 0);
    memset(&transport, 0, sizeof(transport));
    transport.ledger = l;
    transport.expected_timeout = YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    transport.bump_after_segment = -1;
    transport.submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    transport.complete_value = 1;
    g->fw_ready = 1;
    g->gmu[YUDI_GMU_CM3_SYSRESET] = 1;
    g->binding.ledger = l;
    g->binding.evidence = make_evidence(l);
    g->binding.evidence.baseline_confirmed = 1;
    g->binding.evidence.baseline_generation = 1;
    g->binding.evidence.rsc_freshness_confirmed = 1;
    g->binding.client_id = 0;
    g->binding.node_id = NODE_A;
    g->binding.bucket = YUDI_VM_BUCKET_AMC;
    g->binding.tcs = 0;
    g->binding.tcs_wait_mask = 1u;
    g->binding.baseline = baseline;
    g->binding.baseline_count = count;
    g->binding.transport.send_segment = fake_send;
    g->binding.transport.cookie = &transport;

    memset(&ops, 0, sizeof(ops));
    ops.cookie = g;
    ops.read32 = gmu_read;
    ops.write32 = gmu_write;
    ops.barrier = gmu_barrier;
    ops.ddr_commit = gmu_ddr;
    ops.wait_us = gmu_wait;
    ops.load_block = gmu_load;
    ops.prealloc_block = gmu_prealloc;
    memset(&config, 0, sizeof(config));
    config.hfi_table_iova = 0x60100000;
    config.log_iova = 0x60104000;
    config.chipid = 0x7030002;
    config.prerequisites_ready = 1;
    config.poll_count = 10;

    yudi_gmu_init(&device);
    device.firmware_loaded = 1;
    assert(yudi_gmu_prepare(&device, &ops, &config, &result) == YUDI_GMU_OK);
    assert(yudi_gmu_start(&device, &ops, 781250, 10, &result) ==
           YUDI_GMU_PREREQUISITE);
    assert(g->ddr_calls == 1);
    assert(transport.calls == 0);
    assert(device.poisoned == 0);
    assert(device.fw_ready == 0);
    assert(g->release_after_ddr == 0);
    assert(g->gmu[YUDI_GMU_CM3_SYSRESET] == 1);
    assert(result.ddr_commit_result == YUDI_GMU_DDR_REJECTED);
    assert(g->binding.last_status == YUDI_ICC_COMMIT_STATUS_NO_CHANGE);

    /* Same prepared session: remove no-change freshness and retry. */
    g->binding.evidence.rsc_freshness_confirmed = 0;
    assert(yudi_gmu_start(&device, &ops, 781250, 10, &result) == YUDI_GMU_OK);
    assert(transport.calls == 1);
    assert(g->ddr_calls == 2);
    assert(device.poisoned == 0);
    assert(device.fw_ready == 1);
    assert(g->release_after_ddr == 1);
    free(g);
    free(l);
}

static void test_gmu_first_not_submitted_rejection_can_retry(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    GmuFake *g = calloc(1, sizeof(*g));
    YudiGmuDevice device;
    YudiGmuResult result;
    YudiGmuOps ops;
    YudiGmuConfig config;
    Fake transport;

    assert(l != NULL && g != NULL);
    fixture(l);
    memset(&transport, 0, sizeof(transport));
    transport.ledger = l;
    transport.expected_timeout = YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    transport.bump_after_segment = -1;
    transport.submission = YUDI_ICC_SUBMISSION_NOT_SUBMITTED;
    transport.complete_value = 0;
    transport.transport_rc = YUDI_ICC_XFER_REJECTED;
    g->fw_ready = 1;
    g->gmu[YUDI_GMU_CM3_SYSRESET] = 1;
    g->binding.ledger = l;
    g->binding.evidence = make_evidence(l);
    g->binding.client_id = 0;
    g->binding.node_id = NODE_A;
    g->binding.bucket = YUDI_VM_BUCKET_AMC;
    g->binding.tcs = 0;
    g->binding.tcs_wait_mask = 1u;
    g->binding.transport.send_segment = fake_send;
    g->binding.transport.cookie = &transport;

    memset(&ops, 0, sizeof(ops));
    ops.cookie = g;
    ops.read32 = gmu_read;
    ops.write32 = gmu_write;
    ops.barrier = gmu_barrier;
    ops.ddr_commit = gmu_ddr;
    ops.wait_us = gmu_wait;
    ops.load_block = gmu_load;
    ops.prealloc_block = gmu_prealloc;
    memset(&config, 0, sizeof(config));
    config.hfi_table_iova = 0x60100000;
    config.log_iova = 0x60104000;
    config.chipid = 0x7030002;
    config.prerequisites_ready = 1;
    config.poll_count = 10;

    yudi_gmu_init(&device);
    device.firmware_loaded = 1;
    assert(yudi_gmu_prepare(&device, &ops, &config, &result) == YUDI_GMU_OK);
    assert(yudi_gmu_start(&device, &ops, 781250, 10, &result) ==
           YUDI_GMU_PREREQUISITE);
    assert(transport.calls == 1);
    assert(g->ddr_calls == 1);
    assert(result.ddr_commit_result == YUDI_GMU_DDR_REJECTED);
    assert(g->binding.last_status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(g->binding.last_error == YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(g->binding.last_result.transport_calls == 1);
    assert(g->binding.last_result.sent == 0);
    assert(g->binding.last_result.submitted_segments == 0);
    assert(g->binding.last_result.succeeded_segments == 0);
    assert(g->binding.last_result.partial_send == 0);
    assert(g->binding.last_result.retained == 0);
    assert(g->binding.last_result.hardware_retained == 0);
    assert(g->binding.last_result.safe_reject == 1);
    assert(g->binding.last_result.ledger_unsynced == 1);
    assert(device.poisoned == 0);
    assert(device.fw_ready == 0);
    assert(g->release_after_ddr == 0);
    assert(g->gmu[YUDI_GMU_CM3_SYSRESET] == 1);

    /* Correct the transport precondition and retry the same session. */
    transport.transport_rc = YUDI_ICC_XFER_OK;
    transport.submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    transport.complete_value = 1;
    assert(yudi_gmu_start(&device, &ops, 781250, 10, &result) == YUDI_GMU_OK);
    assert(transport.calls == 2);
    assert(g->ddr_calls == 2);
    assert(device.poisoned == 0);
    assert(device.fw_ready == 1);
    assert(g->release_after_ddr == 1);
    free(g);
    free(l);
}

static void fixture_multisegment(YudiProviderLedger *l)
{
    uint32_t nodes[1] = {NODE_A};
    YudiPlClient client;
    YudiPlPath path = {21, 512, NODE_A};
    YudiPlRequest request = {1, 120000, 781250, 1};
    YudiPlAggregate aggregate;
    char name[16];

    assert(yudi_pl_init(l) == 0);
    assert(yudi_pl_add_node(l, NODE_A, 4, 16, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_bind_voter(l, 0) == 0);
    for (unsigned i = 0; i < 17; ++i) {
        snprintf(name, sizeof(name), "B%02u", i);
        assert(yudi_pl_add_bcm_scaled(l, name, 0x50004 + 4 * i, 1000, 4,
                                      i < 16 ? 1 : 2, 1000, 0, 0, 0, 0,
                                      nodes, 1) == 0);
    }
    assert(yudi_pl_set_topology_complete(l, 1) == 0);
    assert(yudi_pl_bind_session(l, boot_session) == 0);
    memset(&client, 0, sizeof(client));
    client.client_id = 0;
    client.dev_name = "gpu0";
    client.tag = YUDI_PL_TAG_AMC;
    client.voter_index = 0;
    assert(yudi_pl_add_client(l, &client) == 0);
    assert(yudi_pl_request(l, 0, &path, &request) == 0);
    for (unsigned i = 0; i < l->num_nodes; ++i) {
        uint32_t sequence = l->last_evidence_sequence + 1;
        assert(yudi_pl_set_observed_floor(l, l->nodes[i].node_id,
                                          0, 0, sequence) == 0);
        assert(yudi_pl_floor_runtime_observed(l, l->nodes[i].node_id, 1) == 0);
    }
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &aggregate) == 0);
    assert(aggregate.recompute_generation == 1);
}

static void binding_defaults(YudiIccCommitBinding *b, YudiProviderLedger *l,
                             Fake *fake)
{
    yudi_icc_commit_binding_init(b);
    b->ledger = l;
    b->evidence = make_evidence(l);
    b->client_id = 0;
    b->node_id = NODE_A;
    b->bucket = YUDI_VM_BUCKET_AMC;
    b->tcs = 0;
    b->tcs_wait_mask = 1u;
    b->transport.send_segment = fake_send;
    b->transport.cookie = fake;
}

static void test_no_change_ddr_is_rejected_and_session_can_retry(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    YudiVmCmd baseline[YUDI_ICC_COMMIT_MAX_COMMANDS];
    unsigned count = 0;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    assert(yudi_icc_commit_build(l, 0, 1u, baseline,
                                 YUDI_ICC_COMMIT_MAX_COMMANDS, &count) == 0);
    fake = make_fake(l);
    binding_defaults(&binding, l, &fake);
    binding.baseline = baseline;
    binding.baseline_count = count;
    binding.evidence.baseline_confirmed = 1;
    binding.evidence.baseline_generation = 1;
    binding.evidence.rsc_freshness_confirmed = 1;

    assert(yudi_icc_commit_ddr(&binding, 781250) == YUDI_GMU_DDR_REJECTED);
    assert(fake.calls == 0);
    assert(binding.last_error == YUDI_ICC_COMMIT_OK);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_NO_CHANGE);
    assert(binding.last_result.no_change == 1);
    assert(binding.last_result.sent == 0);
    assert(binding.last_result.safe_reject == 1);
    assert(binding.last_result.ledger_unsynced == 1);

    /* Clearing only the freshness condition makes the same session send. */
    binding.evidence.rsc_freshness_confirmed = 0;
    assert(yudi_icc_commit_ddr(&binding, 781250) == YUDI_GMU_DDR_COMMITTED);
    assert(fake.calls == 1);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_COMMITTED);
    assert(binding.last_result.transport_calls == 1);
    assert(binding.last_result.succeeded_segments == 1);
    assert(binding.last_result.ledger_unsynced == 0);
    assert(l->synced_generation == 1);
    free(l);
}

static void test_pretransport_evidence_rejection_is_retryable(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    fake = make_fake(l);
    binding_defaults(&binding, l, &fake);
    binding.evidence.all_clients_current = 0;
    assert(yudi_icc_commit_ddr(&binding, 781250) ==
           YUDI_GMU_DDR_REJECTED);
    assert(fake.calls == 0);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_EVIDENCE);
    assert(binding.last_result.safe_reject == 1);
    assert(binding.last_result.retained == 0);
    assert(binding.last_result.hardware_retained == 0);
    assert(binding.last_result.transport_calls == 0);
    free(l);
}

static void test_first_not_submitted_rejection_is_safe(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    YudiIccCommitConfig config;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    Fake fake;
    int rc;

    assert(l != NULL);
    fixture(l);
    fake = make_fake(l);
    fake.transport_rc = YUDI_ICC_XFER_REJECTED;
    fake.complete_value = 0;
    fake.cleanup_rc = 0;
    fake.submission = YUDI_ICC_SUBMISSION_NOT_SUBMITTED;
    binding_defaults(&binding, l, &fake);
    config.timeout_us = YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    config.baseline = (const YudiVmCmd *)0;
    config.baseline_count = 0;
    memset(&proof, 0, sizeof(proof));
    rc = yudi_icc_commit_run(l, &binding.evidence, &binding.transport,
                             &proof, 0, 1u, 0, &config, &result);
    assert(rc == YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(fake.calls == 1);
    assert(result.transport_calls == 1);
    assert(result.submitted_segments == 0);
    assert(result.succeeded_segments == 0);
    assert(result.sent == 0);
    assert(result.partial_send == 0);
    assert(result.retained == 0);
    assert(result.hardware_retained == 0);
    assert(result.ledger_unsynced == 1);
    assert(result.safe_reject == 1);

    assert(yudi_icc_commit_ddr(&binding, 781250) ==
           YUDI_GMU_DDR_REJECTED);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(binding.last_transport_rc == YUDI_ICC_XFER_REJECTED);
    assert(binding.last_cleanup_rc == 0);
    assert(binding.last_result.partial_send == 0);
    free(l);
}

static void test_preflight_missing_inputs_have_reject_attribution(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    fake = make_fake(l);
    binding_defaults(&binding, l, &fake);

    assert(yudi_icc_commit_ddr(&binding, 0) ==
           YUDI_GMU_DDR_REJECTED);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_INPUT);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(binding.last_result.safe_reject == 1);
    assert(binding.last_result.ledger_unsynced == 1);
    assert(binding.last_result.retained == 0);
    assert(fake.calls == 0);

    binding.transport.send_segment = (void *)0;
    assert(yudi_icc_commit_ddr(&binding, 781250) ==
           YUDI_GMU_DDR_REJECTED);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_INPUT);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(binding.last_result.safe_reject == 1);
    assert(binding.last_result.ledger_unsynced == 1);

    binding.ledger = (YudiProviderLedger *)0;
    assert(yudi_icc_commit_ddr(&binding, 781250) ==
           YUDI_GMU_DDR_REJECTED);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_INPUT);
    assert(binding.last_status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(binding.last_result.safe_reject == 1);
    assert(binding.last_result.ledger_unsynced == 1);
    free(l);
}

static void assert_zero_write_preflight_reject(YudiIccCommitBinding *binding,
                                               const Fake *fake,
                                               int expected_error)
{
    assert(yudi_icc_commit_ddr(binding, 781250) == YUDI_GMU_DDR_REJECTED);
    assert(binding->last_error == expected_error);
    assert(binding->last_status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(binding->last_result.status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(binding->last_result.safe_reject == 1);
    assert(binding->last_result.transport_calls == 0);
    assert(binding->last_result.partial_send == 0);
    assert(binding->last_result.retained == 0);
    assert(binding->last_result.hardware_retained == 0);
    assert(binding->last_result.ledger_unsynced == 1);
    assert(fake->calls == 0);
}

static void test_zero_write_preflight_failures_have_rejected_status(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;

    assert(l != NULL);
    fixture(l);
    fake = make_fake(l);
    binding_defaults(&binding, l, &fake);
    binding.timeout_us = YUDI_ICC_COMMIT_MAX_TIMEOUT_US + 1;
    assert_zero_write_preflight_reject(&binding, &fake,
                                       YUDI_ICC_COMMIT_ERR_INPUT);

    binding_defaults(&binding, l, &fake);
    binding.evidence.observed_generation = 0;
    assert_zero_write_preflight_reject(&binding, &fake,
                                       YUDI_ICC_COMMIT_ERR_EVIDENCE);

    binding_defaults(&binding, l, &fake);
    binding.bucket = YUDI_VM_BUCKETS;
    assert_zero_write_preflight_reject(&binding, &fake,
                                       YUDI_ICC_COMMIT_ERR_INPUT);
    free(l);
}

static void run_rejected_with_submission(unsigned submission)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;
    int rc;

    assert(l != NULL);
    fixture(l);
    fake = make_fake(l);
    fake.transport_rc = YUDI_ICC_XFER_REJECTED;
    fake.complete_value = 0;
    fake.submission = submission;
    binding_defaults(&binding, l, &fake);
    rc = yudi_icc_commit_ddr(&binding, 781250);
    assert(rc != YUDI_GMU_DDR_REJECTED);
    assert(rc < 0 || rc == YUDI_GMU_DDR_PENDING ||
           rc == YUDI_GMU_DDR_TIMEOUT);
    assert(fake.calls == 1);
    assert(binding.last_result.submission == submission);
    assert(binding.last_result.protocol_error == 1);
    assert(binding.last_result.retained == 1);
    assert(binding.last_result.hardware_retained == 1);
    assert(binding.last_result.safe_reject == 0);
    assert(binding.last_result.ledger_unsynced == 1);
    free(l);
}

static void test_rejected_with_submitted_is_protocol_violation(void)
{
    run_rejected_with_submission(YUDI_ICC_SUBMISSION_SUBMITTED);
}

static void test_rejected_with_unknown_is_protocol_violation(void)
{
    run_rejected_with_submission(YUDI_ICC_SUBMISSION_UNKNOWN);
}

static void run_second_segment_failure(int second_rc, int second_complete,
                                       int second_cleanup, int second_submission,
                                       int expected_ddr)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;
    int rc;

    assert(l != NULL);
    fixture_multisegment(l);
    fake = make_fake(l);
    fake.fail_second = 1;
    fake.second_rc = second_rc;
    fake.second_complete = second_complete;
    fake.second_cleanup = second_cleanup;
    fake.second_submission = second_submission;
    binding_defaults(&binding, l, &fake);

    rc = yudi_icc_commit_ddr(&binding, 781250);
    assert(rc == expected_ddr);
    assert(fake.calls == 2);
    assert(binding.last_error == YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(binding.last_result.segment_count == 2);
    assert(binding.last_result.transport_calls == 2);
    assert(binding.last_result.succeeded_segments == 1);
    assert(binding.last_result.segments_done == 1);
    assert(binding.last_result.active_segment == 1);
    assert(binding.last_result.last_segment == 1);
    assert(binding.last_result.partial_send == 1);
    assert(binding.last_result.retained == 1);
    assert(binding.last_result.hardware_retained == 1);
    assert(binding.last_result.ledger_unsynced == 1);
    assert(binding.last_result.safe_reject == 0);
    assert(binding.last_result.transport_rc == second_rc);
    assert(binding.last_result.cleanup_rc == second_cleanup);
    assert(binding.last_transport_rc == second_rc);
    assert(binding.last_cleanup_rc == second_cleanup);
    assert(l->synced_generation == 0);
    free(l);
}

static void test_multisegment_second_failures_are_partial_and_retained(void)
{
    run_second_segment_failure(YUDI_ICC_XFER_REJECTED, 0, 0,
                               YUDI_ICC_SUBMISSION_NOT_SUBMITTED,
                               YUDI_ICC_COMMIT_ERR_RETAINED);
    run_second_segment_failure(YUDI_ICC_XFER_TIMEOUT, 0, 0,
                               YUDI_ICC_SUBMISSION_SUBMITTED,
                               YUDI_GMU_DDR_TIMEOUT);
    run_second_segment_failure(YUDI_ICC_XFER_PENDING, 0, 0,
                               YUDI_ICC_SUBMISSION_UNKNOWN,
                               YUDI_GMU_DDR_PENDING);
    run_second_segment_failure(YUDI_ICC_XFER_OK, 1, 1,
                               YUDI_ICC_SUBMISSION_SUBMITTED,
                               YUDI_ICC_COMMIT_ERR_RETAINED);
}

static void test_generation_changes_are_never_safe_reject(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitBinding binding;
    Fake fake;

    assert(l != NULL);
    fixture_multisegment(l);
    fake = make_fake(l);
    fake.bump_after_segment = 0;
    binding_defaults(&binding, l, &fake);
    assert(yudi_icc_commit_ddr(&binding, 781250) !=
           YUDI_GMU_DDR_REJECTED);
    assert(fake.calls == 1);
    assert(binding.last_result.generation_changed_after_send == 1);
    assert(binding.last_result.partial_send == 1);
    assert(binding.last_result.succeeded_segments == 1);
    assert(binding.last_result.segments_done == 0);
    assert(binding.last_result.retained == 1);
    assert(binding.last_result.hardware_retained == 1);
    assert(binding.last_result.safe_reject == 0);
    assert(binding.last_result.ledger_unsynced == 1);
    free(l);

    l = calloc(1, sizeof(*l));
    assert(l != NULL);
    fixture_multisegment(l);
    fake = make_fake(l);
    fake.bump_after_segment = 16;
    binding_defaults(&binding, l, &fake);
    assert(yudi_icc_commit_ddr(&binding, 781250) !=
           YUDI_GMU_DDR_REJECTED);
    assert(fake.calls == 2);
    assert(binding.last_result.generation_changed_after_send == 1);
    assert(binding.last_result.partial_send == 1);
    assert(binding.last_result.safe_reject == 0);
    assert(binding.last_result.segments_done == 1);
    assert(binding.last_result.succeeded_segments == 2);
    free(l);
}

static void test_txn_exec_exception_paths_stay_retained(void)
{
    YudiIccTxnPlan plan;
    YudiIccTxnExec exec;
    unsigned segment = 99;

    memset(&plan, 0, sizeof(plan));
    plan.segment_count = 1;
    plan.ledger_generation = 7;
    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_done(&exec, 0, 7, 0, 1, 0) ==
           YUDI_ICC_TXN_STATE);
    assert(exec.state == YUDI_ICC_TXN_EXEC_READY);
    assert(yudi_icc_txn_exec_next(&exec, 8, 1, &segment) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
    assert(yudi_icc_txn_exec_next(&exec, 7, 1, &segment) ==
           YUDI_ICC_TXN_STATE);
    assert(yudi_icc_txn_exec_done(&exec, 0, 7, 0, 1, 0) ==
           YUDI_ICC_TXN_STATE);

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 7, 1, &segment) == 0);
    assert(segment == 0 && exec.state == YUDI_ICC_TXN_EXEC_BUSY);
    assert(yudi_icc_txn_exec_done(&exec, 1, 7, 0, 1, 0) ==
           YUDI_ICC_TXN_STATE);
    assert(exec.state == YUDI_ICC_TXN_EXEC_BUSY);
    assert(yudi_icc_txn_exec_done(&exec, 0, 8, 0, 1, 0) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
}

static void test_build_rejects_unpublished_or_bad_capacity(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiVmCmd commands[YUDI_ICC_COMMIT_MAX_COMMANDS];
    unsigned count = 0;

    assert(l != NULL);
    fixture(l);
    assert(yudi_icc_commit_build(l, 0, 1u, commands, 1, &count) ==
           YUDI_ICC_COMMIT_ERR_INPUT);
    l->candidate_dirty = 1;
    assert(yudi_icc_commit_build(l, 0, 1u, commands,
                                 YUDI_ICC_COMMIT_MAX_COMMANDS, &count) ==
           YUDI_ICC_COMMIT_ERR_STATE);
    free(l);
}

int main(void)
{
    test_commit_success_records_platform_generation();
    test_closed_evidence_never_calls_transport();
    test_timeout_is_bounded_before_transport();
    test_unproven_completion_or_cleanup_is_retained();
    test_generation_change_during_payload_is_retained();
    test_request_change_after_write_blocks_publication();
    test_no_change_requires_exact_baseline_and_freshness();
    test_ddr_adapter_binds_ib_and_requires_proven_commit();
    test_ddr_adapter_refuses_inactive_request();
    test_transport_timeout_and_pending_are_classified();
    test_ddr_forwards_timeout_and_pending();
    test_gmu_treats_icc_timeout_as_timeout_and_keeps_cm3_reset();
    test_gmu_no_change_rejection_does_not_poison();
    test_gmu_first_not_submitted_rejection_can_retry();
    test_build_rejects_unpublished_or_bad_capacity();
    test_no_change_ddr_is_rejected_and_session_can_retry();
    test_pretransport_evidence_rejection_is_retryable();
    test_first_not_submitted_rejection_is_safe();
    test_preflight_missing_inputs_have_reject_attribution();
    test_zero_write_preflight_failures_have_rejected_status();
    test_rejected_with_submitted_is_protocol_violation();
    test_rejected_with_unknown_is_protocol_violation();
    test_multisegment_second_failures_are_partial_and_retained();
    test_generation_changes_are_never_safe_reject();
    test_txn_exec_exception_paths_stay_retained();
    puts("PASS: yudi ICC commit is generation-gated, timeout-bounded and "
         "advances only on proven platform completion");
    return 0;
}
