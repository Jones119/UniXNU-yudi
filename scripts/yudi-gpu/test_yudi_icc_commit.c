/* Host tests for gated ICC/RSC aggregate commit orchestration and the GMU
 * ddr_commit adapter. No MMIO, RPMh or hardware is touched. */
#include "yudi_icc_commit.h"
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
    uint32_t expected_timeout;
    int transport_rc, cleanup_rc;
    int bump_generation, add_request;
} Fake;

static int fake_send(void *cookie, unsigned tcs, const YudiVmCmd *commands,
                     const YudiIccTxnSegment *segment, uint32_t timeout_us,
                     uint32_t observed_generation,
                     YudiPlPlatformEvidence *proof, unsigned *complete,
                     int *cleanup_rc)
{
    Fake *f = cookie;
    unsigned i;

    ++f->calls;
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
    *complete = f->complete_value;
    *cleanup_rc = f->cleanup_rc;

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
    f.expected_tcs = 0;
    f.expected_timeout = YUDI_ICC_COMMIT_DEFAULT_TIMEOUT_US;
    return f;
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
    assert(ops.ddr_commit(&binding, 781249) ==
           YUDI_ICC_COMMIT_ERR_EVIDENCE);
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
           YUDI_ICC_COMMIT_ERR_EVIDENCE);
    assert(fake.calls == 0);
    free(l);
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
    test_build_rejects_unpublished_or_bad_capacity();
    puts("PASS: yudi ICC commit is generation-gated, timeout-bounded and "
         "advances only on proven platform completion");
    return 0;
}
