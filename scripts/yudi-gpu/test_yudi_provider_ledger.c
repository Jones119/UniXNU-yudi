/* Host tests for provider-neutral client/path request and evidence leases. */
#include "yudi_provider_ledger.h"

#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static void init_node(YudiProviderLedger *l)
{
    uint32_t nodes[1] = {565};
    assert(yudi_pl_init(l) == 0);
    assert(yudi_pl_add_node(l, 565, 4, 16, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_add_bcm(l, "SH0", 0x50004, 4200000, 64, 1,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_pl_set_topology_complete(l, 1) == 0);
}

static const uint8_t test_session[16] = {
    0x22,0x74,0x3c,0x62,0x49,0x6d,0x49,0x57,
    0x84,0xf7,0x9f,0x51,0xa1,0xd5,0xb2,0x00
};

static void bind_test_session(YudiProviderLedger *l)
{
    assert(yudi_pl_bind_session(l, test_session) == 0);
}

static void confirm_test_floors(YudiProviderLedger *l)
{
    for (unsigned i = 0; i < l->num_nodes; ++i) {
        uint32_t sequence = l->last_evidence_sequence + 1;
        assert(sequence != 0);
        assert(yudi_pl_set_observed_floor(l, l->nodes[i].node_id,
                                          0, 0, sequence) == 0);
        assert(yudi_pl_floor_runtime_observed(l, l->nodes[i].node_id, 1) == 0);
    }
}

static int test_observe(YudiProviderLedger *l, YudiPlPlatformEvidence *ev)
{
    memcpy(ev->boot_session, test_session, sizeof(test_session));
    ev->read_sequence = l->last_evidence_sequence + 1;
    assert(ev->read_sequence != 0);
    return yudi_pl_observe_commit(l, ev);
}

static YudiPlClient client(uint32_t id, const char *dev, uint32_t tag)
{
    YudiPlClient c;
    memset(&c, 0, sizeof(c));
    c.client_id = id;
    c.dev_name = dev;
    c.tag = tag;
    c.voter_index = 0;
    return c;
}

static void test_client_path_metadata_and_generation(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiPlClient c = client(7, "gpu0", YUDI_PL_TAG_ACTIVE_ONLY);
    YudiPlPath path = {21, 512, 565};
    YudiPlRequest req = {1, 120000, 781250, 1};

    assert(l != NULL);
    init_node(l);
    assert(yudi_pl_add_client(l, &c) == 0);
    assert(yudi_pl_request(l, 7, &path, &req) == 0);
    assert(l->requests[0].occupied && l->requests[0].client_id == 7);
    assert(l->requests[0].path.node_id == 565);
    assert(l->requests[0].path.src_id == 21 && l->requests[0].path.dst_id == 512);
    assert(l->requests[0].active == 1 && l->requests[0].synced == 0);
    assert(strcmp(l->clients[0].dev_name, "gpu0") == 0);

    req.generation = 2;
    assert(yudi_pl_request(l, 7, &path, &req) == 0);
    req.generation = 1;
    assert(yudi_pl_request(l, 7, &path, &req) == YUDI_PL_ERR_STALE);
    req.generation = 2;
    {
        YudiPlPath other = path;
        other.node_id = 566;
        assert(yudi_pl_add_node(l, 566, 1, 8,
                                YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
        req.generation = 1;
        assert(yudi_pl_request(l, 7, &other, &req) == YUDI_PL_ERR_STALE);
    }
    req.generation = 3;
    {
        YudiPlPath changed = path;
        changed.src_id = 22;
        assert(yudi_pl_request(l, 7, &changed, &req) == YUDI_PL_ERR_STATE);
        assert(l->requests[0].path.src_id == 21);
    }
    req.generation = UINT32_MAX;
    assert(yudi_pl_request(l, 7, &path, &req) == 0);
    req.generation = 0;
    assert(yudi_pl_request(l, 7, &path, &req) == YUDI_PL_ERR_STALE);

    req.generation = UINT32_MAX;
    req.avg_kbps = 0;
    req.peak_kbps = 0;
    req.active = 0;
    assert(yudi_pl_request(l, 7, &path, &req) == 0);
    assert(l->requests[0].active == 0);
    assert(yudi_vm_recompute(&l->model, 0) == 0);
    assert(l->model.nodes[0].sum_avg[YUDI_VM_BUCKET_AMC] == 0);
    assert(l->model.nodes[0].max_peak[YUDI_VM_BUCKET_AMC] == 0);
    free(l);
}

static void test_floor_provenance_is_not_runtime_observation(void)
{
    YudiProviderLedger l;
    assert(yudi_pl_init(&l) == 0);
    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(l.nodes[0].floor_provenance == YUDI_PL_FLOOR_EXPLICIT_ZERO);
    assert(l.nodes[0].floor_runtime_observed == 0);
    assert(yudi_pl_floor_runtime_observed(&l, 1, 1) == YUDI_PL_ERR_STATE);
    assert(l.nodes[0].floor_runtime_observed == 0);
    assert(yudi_pl_set_observed_floor(&l, 1, 140000, 200000, 0) ==
           YUDI_PL_ERR_EVIDENCE);
    assert(yudi_pl_set_observed_floor(&l, 1, 140000, 200000, 9) == 0);
    assert(l.nodes[0].floor_provenance == YUDI_PL_FLOOR_OBSERVED);
    assert(l.nodes[0].floor_runtime_observed == 0);
    assert(l.nodes[0].floor_read_sequence == 9);
    assert(yudi_pl_floor_runtime_observed(&l, 1, 1) == 0);
    assert(l.nodes[0].floor_runtime_observed == 1);
    assert(l.model.nodes[0].init_avg == 140000);
    assert(l.model.nodes[0].init_peak == 200000);
    assert(yudi_pl_set_observed_floor(&l, 1, 1, 1, 9) == YUDI_PL_ERR_STALE);
    assert(yudi_pl_set_observed_floor(&l, 1, 150000, 210000, 10) == 0);
    assert(l.nodes[0].floor_runtime_observed == 0);
    assert(l.model.nodes[0].init_avg == 150000);
    assert(yudi_pl_floor_runtime_observed(&l, 1, 0) == 0);
}

static void test_unknown_floor_can_import_but_blocks_recompute(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;

    assert(yudi_pl_init(&l) == 0);
    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_UNKNOWN) == 0);
    assert(l.nodes[0].floor_provenance == YUDI_PL_FLOOR_UNKNOWN);
    assert(l.nodes[0].floor_read_sequence == 0);
    assert(yudi_pl_recompute(&l, &out) == YUDI_PL_ERR_FLOOR);
    assert(l.recompute_generation == 0);
    assert(yudi_pl_set_observed_floor(&l, 1, 0, 0, 1) == 0);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(out.recompute_generation == 1);
}

static void test_sync_state_releases_floor_without_send(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;

    assert(yudi_pl_init(&l) == 0);
    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_UNKNOWN) == 0);
    assert(yudi_pl_recompute(&l, &out) == YUDI_PL_ERR_FLOOR);
    assert(yudi_pl_sync_state(&l) == 0);
    assert(l.model.synced_state == 1);
    assert(l.nodes[0].floor_provenance == YUDI_PL_FLOOR_RELEASED);
    assert(l.synced_generation == 0 && l.rsc_generation_valid == 0);
    assert(yudi_pl_set_observed_floor(&l, 1, 1, 1, 2) ==
           YUDI_PL_ERR_STATE);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(out.send_allowed == 0);
}

static void test_invalidated_floor_cannot_participate_in_recompute(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;

    assert(yudi_pl_init(&l) == 0);
    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_set_topology_complete(&l, 1) == 0);
    assert(yudi_pl_set_observed_floor(&l, 1, 140000, 200000, 9) == 0);
    assert(yudi_pl_floor_runtime_observed(&l, 1, 0) == 0);
    assert(l.nodes[0].floor_provenance == YUDI_PL_FLOOR_UNKNOWN);
    assert(l.model.nodes[0].init_avg == 0);
    assert(l.model.nodes[0].init_peak == 0);
    assert(l.topology_complete == 1);
    assert(yudi_pl_recompute(&l, &out) == YUDI_PL_ERR_FLOOR);
    assert(l.recompute_generation == 0);
}

static void test_recompute_generation_wrap_is_rejected_before_publish(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;

    init_node(&l);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(l.candidate_dirty == 0);
    l.recompute_generation = UINT32_MAX;
    assert(yudi_pl_recompute(&l, &out) == YUDI_PL_ERR_STALE);
    assert(l.recompute_generation == UINT32_MAX);
    assert(l.candidate_dirty == 0);
}

static void test_candidate_mutation_requires_new_recompute(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiPlClient c = client(0, "gpu0", YUDI_PL_TAG_AMC);
    YudiPlPath path = {21, 512, 565};
    YudiPlRequest req = {1, 1, 1, 1};
    YudiPlAggregate out;
    YudiPlPlatformEvidence ev;

    assert(l != NULL);
    init_node(l);
    bind_test_session(l);
    confirm_test_floors(l);
    assert(yudi_pl_add_client(l, &c) == 0);
    assert(yudi_pl_request(l, 0, &path, &req) == 0);
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &out) == 0);

    memset(&ev, 0, sizeof(ev));
    ev.voter_index = 0;
    ev.ledger_generation = ev.observed_generation = 1;
    ev.rsc_generation = 77;
    ev.rsc_generation_valid = 1;
    ev.ownership_current = ev.unified_lock_held = 1;
    ev.cross_voter_order_valid = 1;
    ev.freshness = YUDI_PL_FRESH_CURRENT;
    ev.completion = YUDI_PL_COMPLETION_COMPLETE;
    assert(test_observe(l, &ev) == 0);

    req.generation = 2;
    req.avg_kbps = 2;
    assert(yudi_pl_request(l, 0, &path, &req) == 0);
    assert(yudi_pl_snapshot_aggregate(l, &out) == YUDI_PL_ERR_STALE);
    ev.ledger_generation = ev.observed_generation = 1;
    assert(test_observe(l, &ev) != 0);
    assert(l->synced_generation == 0);
    assert(l->requests[0].synced == 0);

    assert(yudi_pl_recompute(l, &out) == 0);
    assert(out.recompute_generation == 2);
    ev.ledger_generation = ev.observed_generation = 2;
    assert(test_observe(l, &ev) == 0);

    YudiPlClient second = client(1, "display0", YUDI_PL_TAG_AMC);
    second.voter_index = 0;
    assert(yudi_pl_add_client(l, &second) == 0);
    assert(l->all_clients_current == 0);
    assert(yudi_pl_recompute(l, &out) == 0);
    assert(out.current_shared_aggregate == 0);
    ev.ledger_generation = ev.observed_generation = 3;
    assert(test_observe(l, &ev) == YUDI_PL_ERR_EVIDENCE);
    free(l);
}

static void test_zero_generation_and_missing_rsc_generation_cannot_sync(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;
    YudiPlPlatformEvidence ev;

    assert(yudi_pl_init(&l) == 0);
    bind_test_session(&l);
    assert(yudi_pl_bind_voter(&l, 0) == 0);
    assert(yudi_pl_set_census(&l, 1, 1) == 0);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == YUDI_PL_ERR_STALE);
    memset(&ev, 0, sizeof(ev));
    ev.voter_index = 0;
    ev.rsc_generation_valid = 1;
    ev.ledger_generation = ev.observed_generation = 0;
    ev.ownership_current = ev.unified_lock_held = 1;
    ev.cross_voter_order_valid = 1;
    ev.freshness = YUDI_PL_FRESH_CURRENT;
    ev.completion = YUDI_PL_COMPLETION_COMPLETE;
    assert(test_observe(&l, &ev) == YUDI_PL_ERR_STALE);

    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_set_topology_complete(&l, 1) == 0);
    confirm_test_floors(&l);
    assert(yudi_pl_set_census(&l, 1, 1) == 0);
    assert(yudi_pl_recompute(&l, &out) == 0);
    ev.ledger_generation = ev.observed_generation = 1;
    ev.rsc_generation = 0;
    assert(test_observe(&l, &ev) == YUDI_PL_ERR_EVIDENCE);
    ev.rsc_generation = 9;
    ev.rsc_generation_valid = 0;
    assert(test_observe(&l, &ev) == YUDI_PL_ERR_EVIDENCE);
    assert(l.synced_generation == 0);
}

static void test_census_publish_flag_and_single_voter_are_enforced(void)
{
    YudiProviderLedger l;
    YudiPlClient apps = client(0, "gpu0", 0);
    YudiPlClient display = client(1, "display0", YUDI_PL_TAG_AMC);
    YudiPlAggregate out;

    display.voter_index = 1;
    assert(yudi_pl_init(&l) == 0);
    assert(yudi_pl_add_client(&l, &apps) == 0);
    assert(l.clients[0].tag == YUDI_PL_TAG_ALWAYS);
    assert(yudi_pl_add_client(&l, &display) == YUDI_PL_ERR_STATE);
    assert(yudi_pl_bind_voter(&l, 1) == YUDI_PL_ERR_STATE);

    assert(yudi_pl_set_census(&l, 1, 0) == 0);
    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_set_topology_complete(&l, 1) == 0);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(out.all_clients_current == 1);
    assert(out.current_shared_aggregate == 0);
}

static void test_partial_census_can_calculate_but_not_publish_current_aggregate(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiPlClient c = client(0, "gpu0", YUDI_PL_TAG_AMC);
    YudiPlPath path = {21, 512, 565};
    YudiPlRequest req = {1, 120000, 781250, 1};
    YudiPlAggregate out;

    assert(l != NULL);
    init_node(l);
    assert(yudi_pl_add_client(l, &c) == 0);
    assert(yudi_pl_request(l, 0, &path, &req) == 0);
    assert(yudi_pl_recompute(l, &out) == 0);
    assert(out.recompute_generation == 1);
    assert(out.current_shared_aggregate == 0);
    assert(out.all_clients_current == 0);
    assert(out.send_allowed == 0);

    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &out) == 0);
    assert(out.current_shared_aggregate == 1);
    assert(out.recompute_generation == 2);
    assert(out.synced_generation == 0);
    assert(l->synced_generation == 0);
    assert(out.send_allowed == 0);
    free(l);
}

static void test_platform_evidence_is_conservative_and_gated(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiPlClient c = client(0, "gpu0", YUDI_PL_TAG_AMC);
    YudiPlPath path = {21, 512, 565};
    YudiPlRequest req = {1, 1, 1, 1};
    YudiPlAggregate out;
    YudiPlPlatformEvidence ev;

    assert(l != NULL);
    init_node(l);
    bind_test_session(l);
    confirm_test_floors(l);
    assert(yudi_pl_add_client(l, &c) == 0);
    assert(yudi_pl_request(l, 0, &path, &req) == 0);
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &out) == 0);

    memset(&ev, 0, sizeof(ev));
    ev.voter_index = 0;
    ev.rsc_generation_valid = 1;
    ev.ledger_generation = 2; /* wrong: current recompute generation is 1 */
    ev.ownership_current = 1;
    ev.unified_lock_held = 1;
    ev.cross_voter_order_valid = 1;
    ev.freshness = YUDI_PL_FRESH_CURRENT;
    ev.completion = YUDI_PL_COMPLETION_COMPLETE;
    assert(test_observe(l, &ev) == YUDI_PL_ERR_STALE);
    assert(l->synced_generation == 0);

    ev.ledger_generation = 1;
    ev.observed_generation = 1;
    ev.rsc_generation = 77;
    ev.rsc_generation_valid = 1;
    ev.ownership_current = 1;
    ev.unified_lock_held = 1;
    ev.cross_voter_order_valid = 1;
    ev.freshness = YUDI_PL_FRESH_CURRENT;
    ev.completion = YUDI_PL_COMPLETION_COMPLETE;
    assert(yudi_pl_set_census(l, 0, 0) == 0);
    assert(test_observe(l, &ev) == YUDI_PL_ERR_EVIDENCE);
    assert(l->synced_generation == 0);
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    ev.freshness = YUDI_PL_FRESH_READ_STABLE_ONLY;
    assert(test_observe(l, &ev) == YUDI_PL_ERR_EVIDENCE);
    ev.freshness = YUDI_PL_FRESH_CURRENT;
    ev.completion = YUDI_PL_COMPLETION_RETAINED;
    assert(test_observe(l, &ev) == YUDI_PL_ERR_EVIDENCE);
    ev.completion = YUDI_PL_COMPLETION_COMPLETE;
    assert(test_observe(l, &ev) == 0);
    assert(l->synced_generation == 1 && l->rsc_generation == 77);
    assert(yudi_pl_snapshot_aggregate(l, &out) == 0);
    assert(out.synced_generation == 1 && out.send_allowed == 0);

    /* A later request invalidates sync until fresh evidence for the new gen. */
    req.generation = 2;
    req.avg_kbps = 2;
    assert(yudi_pl_request(l, 0, &path, &req) == 0);
    assert(yudi_pl_recompute(l, &out) == 0);
    assert(out.synced_generation == 0);
    assert(yudi_pl_snapshot_aggregate(l, &out) == YUDI_PL_ERR_STALE);
    free(l);
}

static void test_unbound_voter_cannot_publish_snapshot(void)
{
    YudiProviderLedger l;
    YudiPlAggregate out;
    YudiPlPlatformEvidence ev;

    assert(yudi_pl_init(&l) == 0);
    bind_test_session(&l);
    assert(l.voter_index == YUDI_PL_VOTER_UNBOUND);
    assert(yudi_pl_add_node(&l, 1, 1, 8, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_set_topology_complete(&l, 1) == 0);
    confirm_test_floors(&l);
    assert(yudi_pl_set_census(&l, 1, 1) == 0);
    assert(yudi_pl_recompute(&l, &out) == 0);
    assert(out.current_shared_aggregate == 1);

    memset(&ev, 0, sizeof(ev));
    ev.voter_index = YUDI_PL_VOTER_UNBOUND;
    ev.ledger_generation = ev.observed_generation = 1;
    ev.rsc_generation = 77;
    ev.rsc_generation_valid = 1;
    ev.ownership_current = ev.unified_lock_held = 1;
    ev.cross_voter_order_valid = 1;
    ev.freshness = YUDI_PL_FRESH_CURRENT;
    ev.completion = YUDI_PL_COMPLETION_COMPLETE;
    assert(test_observe(&l, &ev) == YUDI_PL_ERR_EVIDENCE);
    assert(l.synced_generation == 0);
    assert(yudi_pl_snapshot_aggregate(&l, &out) == YUDI_PL_ERR_STALE);
}

int main(void)
{
    test_unbound_voter_cannot_publish_snapshot();
    test_client_path_metadata_and_generation();
    test_floor_provenance_is_not_runtime_observation();
    test_unknown_floor_can_import_but_blocks_recompute();
    test_sync_state_releases_floor_without_send();
    test_invalidated_floor_cannot_participate_in_recompute();
    test_recompute_generation_wrap_is_rejected_before_publish();
    test_candidate_mutation_requires_new_recompute();
    test_zero_generation_and_missing_rsc_generation_cannot_sync();
    test_census_publish_flag_and_single_voter_are_enforced();
    test_partial_census_can_calculate_but_not_publish_current_aggregate();
    test_platform_evidence_is_conservative_and_gated();
    puts("PASS: yudi provider ledger keeps census/floor/sync evidence separate");
    return 0;
}
