/* Tests for boot-session and read-sequence binding of offline ICC evidence. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "yudi_icc_evidence.h"

static const char session_text[] = "22743C62-496D-4957-84F7-9F51A1D5B200";
static const char other_text[] = "0f8e6a44-7d21-4f91-a563-2c8b7d9e1001";

static void parse(const char *text, uint8_t out[YUDI_IE_SESSION_BYTES])
{
    assert(yudi_ie_parse_session(text, out) == 0);
}

static void init_ready(YudiProviderLedger *l)
{
    YudiPlClient client = {0, 0, YUDI_PL_TAG_AMC, "gpu0", "gpu-ddr", 0};
    YudiPlPath path = {21, 512, 565};
    YudiPlRequest request = {1, 1000, 2000, 1};
    YudiPlAggregate aggregate;

    assert(yudi_pl_init(l) == 0);
    assert(yudi_ie_bind_session(l, session_text) == 0);
    assert(yudi_pl_add_node(l, 565, 1, 8,
                            YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_add_bcm(l, "SH0", 0x50004, 4200000, 64, 1,
                          0, 0, 0, 0, (const uint32_t[]){565}, 1) == 0);
    assert(yudi_pl_add_client(l, &client) == 0);
    assert(yudi_pl_request(l, 0, &path, &request) == 0);
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_set_topology_complete(l, 1) == 0);
    assert(yudi_ie_floor_read(l, 565, 20, 1, 0, 0, 1) == 0);
    assert(yudi_pl_recompute(l, &aggregate) == 0);
    assert(aggregate.runtime_floors_current == 1);
}

static YudiPlPlatformEvidence commit_evidence(uint32_t sequence)
{
    YudiPlPlatformEvidence e;
    memset(&e, 0, sizeof(e));
    parse(session_text, e.boot_session);
    e.read_sequence = sequence;
    e.voter_index = 0;
    e.ledger_generation = e.observed_generation = 1;
    e.rsc_generation = 77;
    e.rsc_generation_valid = 1;
    e.ownership_current = e.unified_lock_held = 1;
    e.cross_voter_order_valid = 1;
    e.freshness = YUDI_PL_FRESH_CURRENT;
    e.completion = YUDI_PL_COMPLETION_COMPLETE;
    return e;
}

static void test_uuid_validation_and_single_session_binding(void)
{
    YudiProviderLedger l;
    uint8_t uuid[16], nil[16];

    parse(session_text, uuid);
    assert(uuid[0] == 0x22 && uuid[3] == 0x62);
    assert(uuid[8] == 0x84 && uuid[15] == 0x00);
    memset(nil, 0, sizeof(nil));
    memcpy(uuid, nil, sizeof(uuid));
    assert(yudi_ie_parse_session("00000000-0000-0000-0000-000000000000",
                                 uuid) == YUDI_IE_ERR_SESSION);
    assert(yudi_ie_parse_session("22743c62-496d-4957-84f7-9f51a1d5b200",
                                 uuid) == 0);
    assert(yudi_ie_parse_session("22743C62496D-4957-84F7-9F51A1D5B200",
                                 uuid) == YUDI_IE_ERR_SESSION);
    assert(yudi_ie_parse_session("22743C62-496D-4957-84F7-9F51A1D5B20",
                                 uuid) == YUDI_IE_ERR_SESSION);
    assert(yudi_ie_parse_session("22743C62-496D-4957-84F7-9F51A1D5B20G",
                                 uuid) == YUDI_IE_ERR_SESSION);

    assert(yudi_pl_init(&l) == 0);
    assert(yudi_ie_floor_read(&l, 565, 1, 1, 0, 0, 1) ==
           YUDI_IE_ERR_SESSION);
    assert(yudi_ie_bind_session(&l, session_text) == 0);
    assert(yudi_ie_bind_session(&l, session_text) == 0);
    assert(yudi_ie_bind_session(&l, other_text) == YUDI_IE_ERR_SESSION);
}

static void test_floor_sequence_and_explicit_source_confirmation(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;

    init_ready(&l);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == YUDI_PL_ERR_STALE);
    assert(yudi_ie_floor_read(&l, 565, 21, 1, 140000, 200000, 0) == 0);
    assert(l.nodes[0].floor_runtime_observed == 0);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(out.recompute_generation == 2);
    assert(out.runtime_floors_current == 0);
    assert(out.current_shared_aggregate == 0);
    {
        YudiPlPlatformEvidence unconfirmed = commit_evidence(100);
        unconfirmed.ledger_generation = unconfirmed.observed_generation = 2;
        assert(yudi_ie_observe_commit(&l, &unconfirmed) ==
               YUDI_PL_ERR_EVIDENCE);
    }

    assert(yudi_ie_floor_read(&l, 565, 101, 1, 140000, 200000, 1) == 0);
    assert(l.nodes[0].floor_runtime_observed == 1);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(out.recompute_generation == 3);
    assert(yudi_ie_floor_read(&l, 565, 101, 1, 1, 1, 1) ==
           YUDI_IE_ERR_STALE);
    assert(yudi_ie_floor_read(&l, 565, 100, 1, 1, 1, 1) ==
           YUDI_IE_ERR_STALE);
    assert(l.model.nodes[0].init_avg == 140000);
}

static void test_failed_new_read_revokes_old_snapshot(void)
{
    YudiProviderLedger l;
    YudiPlPlatformEvidence e;
    YudiPlAggregate out;

    init_ready(&l);
    /* The helper's first recompute is generation 1. */
    e = commit_evidence(100);
    assert(yudi_ie_observe_commit(&l, &e) == 0);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == 0);

    assert(yudi_ie_floor_read(&l, 565, 101, 0, 0, 0, 0) ==
           YUDI_IE_ERR_READ);
    assert(l.nodes[0].floor_provenance == YUDI_PL_FLOOR_UNKNOWN);
    assert(l.synced_generation == 0 && l.rsc_generation_valid == 0);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == YUDI_PL_ERR_STALE);
    assert(yudi_ie_observe_commit(&l, &e) == YUDI_IE_ERR_STALE);
    assert(yudi_pl_recompute(&l, &out) == YUDI_PL_ERR_FLOOR);
}

static void test_commit_rejects_wrong_session_replay_and_failed_freshness(void)
{
    YudiProviderLedger l;
    YudiPlPlatformEvidence e;
    YudiPlAggregate out;
    uint8_t original[16];

    init_ready(&l);
    e = commit_evidence(100);
    assert(yudi_ie_observe_commit(&l, &e) == 0);
    parse(session_text, original);

    parse(other_text, e.boot_session);
    e.read_sequence = 101;
    assert(yudi_ie_observe_commit(&l, &e) == YUDI_IE_ERR_SESSION);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == 0);

    memcpy(e.boot_session, original, sizeof(original));
    e.read_sequence = 100;
    assert(yudi_ie_observe_commit(&l, &e) == YUDI_IE_ERR_STALE);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == 0);

    e.read_sequence = 101;
    e.freshness = YUDI_PL_FRESH_READ_STABLE_ONLY;
    assert(yudi_ie_observe_commit(&l, &e) == YUDI_PL_ERR_EVIDENCE);
    assert(l.synced_generation == 0 && l.rsc_generation_valid == 0);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == YUDI_PL_ERR_STALE);

    e = commit_evidence(102);
    assert(yudi_ie_observe_commit(&l, &e) == 0);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == 0);
}

static void test_invalid_inputs_and_sequence_wrap(void)
{
    YudiProviderLedger l;
    YudiPlPlatformEvidence e;

    assert(yudi_ie_parse_session(NULL, (uint8_t[16]){0}) ==
           YUDI_IE_ERR_INPUT);
    assert(yudi_ie_bind_session(NULL, session_text) == YUDI_IE_ERR_INPUT);
    assert(yudi_pl_init(&l) == 0);
    assert(yudi_ie_observe_commit(&l, &e) == YUDI_IE_ERR_SESSION);
    assert(yudi_ie_floor_read(&l, 565, 1, 1, 0, 0, 1) ==
           YUDI_IE_ERR_SESSION);
    assert(yudi_ie_bind_session(&l, session_text) == 0);
    assert(yudi_ie_floor_read(&l, 999, 1, 1, 0, 0, 1) ==
           YUDI_IE_ERR_STATE);
    assert(yudi_ie_floor_read(&l, 999, 1, 0, 0, 0, 0) ==
           YUDI_IE_ERR_INPUT);
    assert(l.last_evidence_sequence == 0);
    assert(yudi_ie_floor_read(&l, 565, 0, 1, 0, 0, 1) ==
           YUDI_IE_ERR_STALE);
    assert(yudi_ie_floor_read(&l, 565, 1, 0, 0, 0, 1) ==
           YUDI_IE_ERR_INPUT);
    assert(yudi_ie_floor_read(&l, 565, 1, 2, 0, 0, 0) ==
           YUDI_IE_ERR_INPUT);

    l.last_evidence_sequence = UINT32_MAX;
    e = commit_evidence(0);
    assert(yudi_ie_observe_commit(&l, &e) != YUDI_IE_OK);
    e.read_sequence = 1;
    assert(yudi_ie_observe_commit(&l, &e) == YUDI_IE_ERR_STALE);
    assert(l.last_evidence_sequence == UINT32_MAX);
}

static void test_unbound_ledger_cannot_commit_without_session(void)
{
    YudiProviderLedger l;
    YudiPlClient c = {0, 0, YUDI_PL_TAG_AMC, "gpu0", "gpu-ddr", 0};
    YudiPlPath path = {21, 512, 565};
    YudiPlRequest req = {1, 1, 1, 1};
    YudiPlPlatformEvidence e;
    YudiPlAggregate out;

    assert(yudi_pl_init(&l) == 0);
    assert(yudi_pl_add_node(&l, 565, 1, 8,
                            YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_add_client(&l, &c) == 0);
    assert(yudi_pl_request(&l, 0, &path, &req) == 0);
    assert(yudi_pl_set_census(&l, 1, 1) == 0);
    assert(yudi_pl_set_topology_complete(&l, 1) == 0);
    assert(yudi_pl_recompute(&l, &out) == 0);
    e = commit_evidence(1);
    memset(e.boot_session, 0, sizeof(e.boot_session));
    assert(yudi_pl_observe_commit(&l, &e) == YUDI_PL_ERR_EVIDENCE);
}

int main(void)
{
    test_unbound_ledger_cannot_commit_without_session();
    test_uuid_validation_and_single_session_binding();
    test_floor_sequence_and_explicit_source_confirmation();
    test_failed_new_read_revokes_old_snapshot();
    test_commit_rejects_wrong_session_replay_and_failed_freshness();
    test_invalid_inputs_and_sequence_wrap();
    puts("PASS: yudi ICC evidence binds session, sequence and read outcome");
    return 0;
}
