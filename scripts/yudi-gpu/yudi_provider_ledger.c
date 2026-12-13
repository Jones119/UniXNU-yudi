/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_provider_ledger.h"

static void pl_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static int node_index(const YudiProviderLedger *l, uint32_t node_id)
{
    for (unsigned i = 0; i < l->num_nodes; ++i)
        if (l->nodes[i].node_id == node_id) return (int)i;
    return -1;
}

static int client_index(const YudiProviderLedger *l, uint32_t client_id)
{
    for (unsigned i = 0; i < l->num_clients; ++i)
        if (l->clients[i].occupied && l->clients[i].client_id == client_id)
            return (int)i;
    return -1;
}

static void invalidate_candidate(YudiProviderLedger *l, unsigned census_changed,
                                 unsigned topology_changed)
{
    l->current_shared_aggregate = 0;
    l->candidate_dirty = 1;
    l->rsc_generation = 0;
    l->rsc_generation_valid = 0;
    l->synced_generation = 0;
    /* A new client invalidates census completeness; a new node/BCM invalidates
     * topology completeness. Request updates alone do neither. */
    if (census_changed) {
        l->all_clients_current = 0;
        l->census_shared_asserted = 0;
    }
    if (topology_changed) l->topology_complete = 0;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        l->requests[i].synced = 0;
}

int yudi_pl_init(YudiProviderLedger *l)
{
    if (!l) return YUDI_PL_ERR_INPUT;
    pl_zero(l, sizeof(*l));
    l->voter_index = YUDI_PL_VOTER_UNBOUND;
    return yudi_vm_init(&l->model) == 0 ? YUDI_PL_OK : YUDI_PL_ERR_INPUT;
}

int yudi_pl_bind_session(YudiProviderLedger *l, const uint8_t session[16])
{
    unsigned nonzero = 0, same = 1;
    if (!l || !session) return YUDI_PL_ERR_INPUT;
    for (unsigned i = 0; i < 16; ++i) {
        nonzero |= session[i];
        if (l->session_bound && l->boot_session[i] != session[i]) same = 0;
    }
    if (!nonzero) return YUDI_PL_ERR_EVIDENCE;
    if (l->session_bound && !same) return YUDI_PL_ERR_STATE;
    if (!l->session_bound) {
        for (unsigned i = 0; i < 16; ++i) l->boot_session[i] = session[i];
        l->session_bound = 1;
    }
    return YUDI_PL_OK;
}

int yudi_pl_invalidate_sync(YudiProviderLedger *l)
{
    if (!l) return YUDI_PL_ERR_INPUT;
    l->rsc_generation = 0;
    l->rsc_generation_valid = 0;
    l->synced_generation = 0;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        l->requests[i].synced = 0;
    return YUDI_PL_OK;
}

int yudi_pl_revoke_floor_read(YudiProviderLedger *l, uint32_t node_id,
                              uint32_t sequence)
{
    int index;
    if (!l || !sequence || l->model.synced_state)
        return YUDI_PL_ERR_EVIDENCE;
    index = node_index(l, node_id);
    if (index < 0) return YUDI_PL_ERR_INPUT;
    if (l->last_evidence_sequence == UINT32_MAX ||
        sequence <= l->last_evidence_sequence) return YUDI_PL_ERR_STALE;
    l->last_evidence_sequence = sequence;
    l->nodes[index].floor_provenance = YUDI_PL_FLOOR_UNKNOWN;
    l->nodes[index].floor_runtime_observed = 0;
    l->nodes[index].floor_read_sequence = 0;
    l->model.nodes[index].init_avg = 0;
    l->model.nodes[index].init_peak = 0;
    invalidate_candidate(l, 0, 0);
    return YUDI_PL_OK;
}

unsigned yudi_pl_runtime_floors_current(const YudiProviderLedger *l)
{
    if (!l || !l->session_bound) return 0;
    if (l->model.synced_state) return 1;
    if (!l->num_nodes) return 0;
    for (unsigned i = 0; i < l->num_nodes; ++i)
        if (l->nodes[i].floor_provenance != YUDI_PL_FLOOR_OBSERVED ||
            !l->nodes[i].floor_runtime_observed ||
            !l->nodes[i].floor_read_sequence)
            return 0;
    return 1;
}

int yudi_pl_add_node(YudiProviderLedger *l, uint32_t node_id,
                     uint32_t channels, uint32_t buswidth,
                     unsigned floor_provenance)
{
    uint64_t floor = 0;
    int rc;

    if (!l || floor_provenance > YUDI_PL_FLOOR_EXPLICIT_ZERO ||
        l->model.synced_state)
        return YUDI_PL_ERR_FLOOR;
    if (l->num_nodes >= YUDI_VM_MAX_NODES || node_index(l, node_id) >= 0)
        return YUDI_PL_ERR_FULL;
    if (floor_provenance == YUDI_PL_FLOOR_OBSERVED)
        return YUDI_PL_ERR_STATE; /* observation must come from a separate call */
    rc = yudi_vm_add_node(&l->model, node_id, channels, buswidth, floor, floor);
    if (rc != 0) return YUDI_PL_ERR_INPUT;
    YudiPlNodeMeta *meta = &l->nodes[l->num_nodes++];
    pl_zero(meta, sizeof(*meta));
    meta->node_id = node_id;
    meta->channels = channels;
    meta->buswidth = buswidth;
    meta->floor_provenance = (uint8_t)floor_provenance;
    l->model.nodes[l->num_nodes - 1].init_avg = 0;
    l->model.nodes[l->num_nodes - 1].init_peak = 0;
    invalidate_candidate(l, 0, 1);
    return YUDI_PL_OK;
}

int yudi_pl_floor_runtime_observed(YudiProviderLedger *l, uint32_t node_id,
                                   unsigned observed)
{
    int index;
    if (!l || observed > 1) return YUDI_PL_ERR_INPUT;
    index = node_index(l, node_id);
    if (index < 0) return YUDI_PL_ERR_INPUT;
    if (observed && l->nodes[index].floor_provenance != YUDI_PL_FLOOR_OBSERVED)
        return YUDI_PL_ERR_STATE;
    if (!observed && l->nodes[index].floor_provenance == YUDI_PL_FLOOR_OBSERVED) {
        l->nodes[index].floor_provenance = YUDI_PL_FLOOR_UNKNOWN;
        l->nodes[index].floor_read_sequence = 0;
        l->model.nodes[index].init_avg = 0;
        l->model.nodes[index].init_peak = 0;
        invalidate_candidate(l, 0, 0);
    }
    l->nodes[index].floor_runtime_observed = !!observed;
    return YUDI_PL_OK;
}

int yudi_pl_set_topology_complete(YudiProviderLedger *l, unsigned complete)
{
    if (!l || complete > 1) return YUDI_PL_ERR_INPUT;
    if (l->topology_complete == !!complete) return YUDI_PL_OK;
    l->topology_complete = !!complete;
    l->current_shared_aggregate = 0;
    l->candidate_dirty = 1;
    l->rsc_generation = 0;
    l->rsc_generation_valid = 0;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        l->requests[i].synced = 0;
    return YUDI_PL_OK;
}

int yudi_pl_set_observed_floor(YudiProviderLedger *l, uint32_t node_id,
                               uint64_t avg, uint64_t peak,
                               uint32_t read_sequence)
{
    int index;
    if (!l || !read_sequence) return YUDI_PL_ERR_EVIDENCE;
    if (l->model.synced_state) return YUDI_PL_ERR_STATE;
    index = node_index(l, node_id);
    if (index < 0) return YUDI_PL_ERR_INPUT;
    if (l->last_evidence_sequence == UINT32_MAX ||
        read_sequence <= l->last_evidence_sequence ||
        (l->nodes[index].floor_provenance == YUDI_PL_FLOOR_OBSERVED &&
         read_sequence <= l->nodes[index].floor_read_sequence))
        return YUDI_PL_ERR_STALE;
    l->model.nodes[index].init_avg = avg;
    l->model.nodes[index].init_peak = peak;
    l->nodes[index].floor_provenance = YUDI_PL_FLOOR_OBSERVED;
    l->nodes[index].floor_runtime_observed = 0;
    l->nodes[index].floor_read_sequence = read_sequence;
    l->last_evidence_sequence = read_sequence;
    invalidate_candidate(l, 0, 0);
    return YUDI_PL_OK;
}

int yudi_pl_bind_voter(YudiProviderLedger *l, uint32_t voter_index)
{
    if (!l || voter_index > 1) return YUDI_PL_ERR_INPUT;
    if (l->num_clients || l->model.num_bcms) return YUDI_PL_ERR_STATE;
    if (l->voter_index == voter_index) return YUDI_PL_OK;
    if (l->voter_index != YUDI_PL_VOTER_UNBOUND) return YUDI_PL_ERR_STATE;
    l->voter_index = voter_index;
    return YUDI_PL_OK;
}

int yudi_pl_add_bcm_scaled(YudiProviderLedger *l, const char *name,
                           uint32_t address, uint32_t unit, uint32_t width,
                           uint32_t vcd, uint32_t vote_scale,
                           uint32_t enable_mask, uint32_t perf_mode_mask,
                           int keepalive, int keepalive_early,
                           const uint32_t *node_ids, unsigned num_nodes)
{
    int rc;
    if (!l) return YUDI_PL_ERR_INPUT;
    rc = yudi_vm_add_bcm_scaled(&l->model, name, address, unit, width, vcd,
                                vote_scale, enable_mask, perf_mode_mask,
                                keepalive, keepalive_early,
                                node_ids, num_nodes);
    if (rc != 0) return YUDI_PL_ERR_INPUT;
    invalidate_candidate(l, 0, 1);
    return YUDI_PL_OK;
}

int yudi_pl_add_bcm(YudiProviderLedger *l, const char *name, uint32_t address,
                    uint32_t unit, uint32_t width, uint32_t vcd,
                    uint32_t enable_mask, uint32_t perf_mode_mask,
                    int keepalive, int keepalive_early,
                    const uint32_t *node_ids, unsigned num_nodes)
{
    return yudi_pl_add_bcm_scaled(l, name, address, unit, width, vcd, 1000,
                                  enable_mask, perf_mode_mask,
                                  keepalive, keepalive_early,
                                  node_ids, num_nodes);
}

int yudi_pl_sync_state(YudiProviderLedger *l)
{
    unsigned i;
    int rc;
    if (!l) return YUDI_PL_ERR_INPUT;
    rc = yudi_vm_sync_state(&l->model);
    if (rc != 0) return YUDI_PL_ERR_INPUT;
    for (i = 0; i < l->num_nodes; ++i) {
        l->nodes[i].floor_provenance = YUDI_PL_FLOOR_RELEASED;
        l->nodes[i].floor_runtime_observed = 0;
        l->nodes[i].floor_read_sequence = 0;
    }
    invalidate_candidate(l, 0, 0);
    return YUDI_PL_OK;
}

int yudi_pl_add_client(YudiProviderLedger *l, const YudiPlClient *client)
{
    YudiPlClient *slot;
    if (!l || !client || !client->dev_name ||
        client->client_id >= YUDI_PL_MAX_CLIENTS || client->voter_index > 1 ||
        (client->tag & ~(YUDI_PL_TAG_ALWAYS | YUDI_PL_TAG_PERF)))
        return YUDI_PL_ERR_INPUT;
    if (l->voter_index != YUDI_PL_VOTER_UNBOUND &&
        l->voter_index != client->voter_index)
        return YUDI_PL_ERR_STATE;
    if (client_index(l, client->client_id) >= 0) return YUDI_PL_ERR_STATE;
    if (l->num_clients >= YUDI_PL_MAX_CLIENTS) return YUDI_PL_ERR_FULL;
    if (l->voter_index == YUDI_PL_VOTER_UNBOUND)
        l->voter_index = client->voter_index;
    slot = &l->clients[l->num_clients++];
    slot->client_id = client->client_id;
    slot->voter_index = client->voter_index;
    slot->tag = client->tag;
    slot->dev_name = client->dev_name;
    slot->path_name = client->path_name;
    if (!slot->tag) slot->tag = YUDI_PL_TAG_ALWAYS;
    slot->occupied = 1;
    invalidate_candidate(l, 1, 0);
    return YUDI_PL_OK;
}

static YudiPlRequestRecord *request_record(YudiProviderLedger *l,
                                           uint32_t client_id,
                                           uint32_t node_id)
{
    int free_slot = -1;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i) {
        YudiPlRequestRecord *r = &l->requests[i];
        if (r->occupied && r->client_id == client_id &&
            r->path.node_id == node_id)
            return r;
        if (!r->occupied && free_slot < 0) free_slot = (int)i;
    }
    return free_slot >= 0 ? &l->requests[free_slot]
                          : (YudiPlRequestRecord *)0;
}

int yudi_pl_request(YudiProviderLedger *l, uint32_t client_id,
                    const YudiPlPath *path, const YudiPlRequest *request)
{
    int client;
    YudiPlRequestRecord *record;
    uint32_t node_id;
    int rc;

    if (!l || !path || !request || request->active > 1)
        return YUDI_PL_ERR_INPUT;
    client = client_index(l, client_id);
    if (client < 0 || node_index(l, path->node_id) < 0)
        return YUDI_PL_ERR_INPUT;
    node_id = path->node_id;
    record = request_record(l, client_id, node_id);
    if (!record) return YUDI_PL_ERR_FULL;
    if (record->occupied &&
        (record->path.src_id != path->src_id ||
         record->path.dst_id != path->dst_id))
        return YUDI_PL_ERR_STATE;
    if (record->occupied &&
        (request->generation < record->generation ||
         (record->generation == UINT32_MAX && request->generation == 0)))
        return YUDI_PL_ERR_STALE;
    if (!record->occupied && request->generation == 0)
        return YUDI_PL_ERR_INPUT;

    rc = yudi_vm_request(&l->model, client_id, node_id, request->generation,
                         l->clients[client].tag,
                         request->active ? request->avg_kbps : 0,
                         request->active ? request->peak_kbps : 0);
    if (rc == YUDI_VM_ERR_STALE) return YUDI_PL_ERR_STALE;
    if (rc == YUDI_VM_ERR_FULL) return YUDI_PL_ERR_FULL;
    if (rc == YUDI_VM_ERR_OVERFLOW) return YUDI_PL_ERR_STATE;
    if (rc != 0) return YUDI_PL_ERR_INPUT;
    if (!record->occupied) pl_zero(record, sizeof(*record));
    record->occupied = 1;
    record->client_id = client_id;
    record->generation = request->generation;
    record->path.src_id = path->src_id;
    record->path.dst_id = path->dst_id;
    record->path.node_id = path->node_id;
    record->tag = l->clients[client].tag;
    record->avg_kbps = request->avg_kbps;
    record->peak_kbps = request->peak_kbps;
    record->active = request->active;
    record->synced = 0;
    invalidate_candidate(l, 0, 0);
    return YUDI_PL_OK;
}

int yudi_pl_set_census(YudiProviderLedger *l, unsigned all_current,
                       unsigned current_shared_aggregate)
{
    if (!l || all_current > 1 || current_shared_aggregate > 1)
        return YUDI_PL_ERR_INPUT;
    if (current_shared_aggregate && !all_current)
        return YUDI_PL_ERR_EVIDENCE;
    l->all_clients_current = !!all_current;
    l->census_shared_asserted = !!current_shared_aggregate;
    l->current_shared_aggregate = l->all_clients_current &&
                                  l->census_shared_asserted &&
                                  l->topology_complete &&
                                  !l->candidate_dirty;
    l->rsc_generation = 0;
    l->rsc_generation_valid = 0;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        l->requests[i].synced = 0;
    return YUDI_PL_OK;
}

static void fill_aggregate(const YudiProviderLedger *l,
                           YudiPlAggregate *out, unsigned current)
{
    out->recompute_generation = l->recompute_generation;
    out->synced_generation = l->synced_generation;
    out->rsc_generation = l->rsc_generation;
    out->all_clients_current = l->all_clients_current;
    out->current_shared_aggregate = !!current;
    out->topology_complete = l->topology_complete;
    out->candidate_dirty = l->candidate_dirty;
    out->rsc_generation_valid = l->rsc_generation_valid;
    out->runtime_floors_current = yudi_pl_runtime_floors_current(l);
    out->send_allowed = 0;
}

int yudi_pl_recompute(YudiProviderLedger *l, YudiPlAggregate *out)
{
    int rc;
    if (!l || !out) return YUDI_PL_ERR_INPUT;
    if (l->recompute_generation == UINT32_MAX)
        return YUDI_PL_ERR_STALE;
    if (!l->model.synced_state) {
        for (unsigned i = 0; i < l->num_nodes; ++i)
            if (l->nodes[i].floor_provenance == YUDI_PL_FLOOR_UNKNOWN)
                return YUDI_PL_ERR_FLOOR;
    }
    rc = yudi_vm_recompute(&l->model, 0);
    if (rc != 0) return YUDI_PL_ERR_STATE;
    ++l->recompute_generation;
    /* Recompute invalidates the assumption that old per-request sync flags
     * describe this candidate generation. */
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        l->requests[i].synced = 0;
    l->current_shared_aggregate = l->all_clients_current &&
                                 l->census_shared_asserted &&
                                 l->topology_complete &&
                                 (!l->session_bound ||
                                  yudi_pl_runtime_floors_current(l));
    l->candidate_dirty = 0;
    l->rsc_generation = 0;
    l->rsc_generation_valid = 0;
    fill_aggregate(l, out, l->current_shared_aggregate);
    return YUDI_PL_OK;
}

int yudi_pl_observe_commit(YudiProviderLedger *l,
                           const YudiPlPlatformEvidence *evidence)
{
    unsigned same_session = 1;
    if (!l || !evidence) return YUDI_PL_ERR_INPUT;
    if (!l->session_bound) return YUDI_PL_ERR_EVIDENCE;
    if (l->session_bound) {
        for (unsigned i = 0; i < 16; ++i)
            if (l->boot_session[i] != evidence->boot_session[i])
                same_session = 0;
        if (!same_session) return YUDI_PL_ERR_EVIDENCE;
        if (!evidence->read_sequence ||
            l->last_evidence_sequence == UINT32_MAX ||
            evidence->read_sequence <= l->last_evidence_sequence)
            return YUDI_PL_ERR_STALE;
        l->last_evidence_sequence = evidence->read_sequence;
        (void)yudi_pl_invalidate_sync(l);
    }
    if (l->voter_index > 1 || evidence->voter_index > 1)
        return YUDI_PL_ERR_EVIDENCE;
    if (!l->recompute_generation || l->candidate_dirty ||
        evidence->ledger_generation != l->recompute_generation ||
        evidence->observed_generation != l->recompute_generation ||
        evidence->voter_index != l->voter_index)
        return YUDI_PL_ERR_STALE;
    if (!evidence->rsc_generation_valid || !evidence->rsc_generation ||
        !evidence->ownership_current || !evidence->unified_lock_held ||
        !evidence->cross_voter_order_valid ||
        evidence->freshness != YUDI_PL_FRESH_CURRENT ||
        evidence->completion != YUDI_PL_COMPLETION_COMPLETE)
        return YUDI_PL_ERR_EVIDENCE;
    if (!l->all_clients_current || !l->census_shared_asserted ||
        !l->topology_complete || !l->current_shared_aggregate ||
        !yudi_pl_runtime_floors_current(l))
        return YUDI_PL_ERR_EVIDENCE;
    l->synced_generation = l->recompute_generation;
    l->rsc_generation = evidence->rsc_generation;
    l->rsc_generation_valid = 1;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        if (l->requests[i].occupied) l->requests[i].synced = 1;
    return YUDI_PL_OK;
}

int yudi_pl_snapshot_aggregate(const YudiProviderLedger *l,
                               YudiPlAggregate *out)
{
    if (!l || !out) return YUDI_PL_ERR_INPUT;
    if (!l->recompute_generation || l->candidate_dirty ||
        l->synced_generation != l->recompute_generation ||
        !l->rsc_generation_valid || !l->rsc_generation)
        return YUDI_PL_ERR_STALE;
    fill_aggregate(l, out, l->current_shared_aggregate);
    return YUDI_PL_OK;
}
