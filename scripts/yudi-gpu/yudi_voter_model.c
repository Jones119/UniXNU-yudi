/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_voter_model.h"

static void vm_zero(void *destination, unsigned bytes)
{
    uint8_t *p = (uint8_t *)destination;
    unsigned i;
    for (i = 0; i < bytes; ++i) p[i] = 0;
}

static uint64_t div_min_one(uint64_t num, uint64_t base)
{
    if (num && num < base) return 1;
    return num / base;
}

static int add_u64(uint64_t a, uint64_t b, uint64_t *out)
{
    if (UINT64_MAX - a < b) return YUDI_VM_ERR_OVERFLOW;
    *out = a + b;
    return 0;
}

static int mul_u64(uint64_t a, uint32_t b, uint64_t *out)
{
    if (a && b > UINT64_MAX / a) return YUDI_VM_ERR_OVERFLOW;
    *out = a * b;
    return 0;
}

int yudi_vm_init(YudiVmModel *m)
{
    if (!m) return YUDI_VM_ERR_INPUT;
    vm_zero(m, sizeof(*m));
    return YUDI_VM_OK;
}

int yudi_vm_add_node(YudiVmModel *m, uint32_t node_id, uint32_t channels,
                     uint32_t buswidth, uint64_t init_avg, uint64_t init_peak)
{
    unsigned i;
    if (!m || !channels || !buswidth) return YUDI_VM_ERR_INPUT;
    if (m->num_nodes >= YUDI_VM_MAX_NODES) return YUDI_VM_ERR_FULL;
    for (i = 0; i < m->num_nodes; ++i)
        if (m->nodes[i].node_id == node_id) return YUDI_VM_ERR_INPUT;
    i = m->num_nodes++;
    vm_zero(&m->nodes[i], sizeof(m->nodes[i]));
    m->nodes[i].node_id = node_id;
    m->nodes[i].channels = channels;
    m->nodes[i].buswidth = buswidth;
    m->nodes[i].init_avg = init_avg;
    m->nodes[i].init_peak = init_peak;
    return YUDI_VM_OK;
}

int yudi_vm_add_bcm_scaled(YudiVmModel *m, const char *name, uint32_t address,
                           uint32_t unit, uint32_t width, uint32_t vcd,
                           uint32_t vote_scale,
                           uint32_t enable_mask, uint32_t perf_mode_mask,
                           int keepalive, int keepalive_early,
                           const uint32_t *node_ids, unsigned num_nodes)
{
    YudiVmBcm *b;
    unsigned i, j;
    if (!m || !name || !unit || !node_ids || !num_nodes ||
        num_nodes > YUDI_VM_MAX_NODES_PER_BCM || vcd > 255)
        return YUDI_VM_ERR_INPUT;
    if (m->num_bcms >= YUDI_VM_MAX_BCMS) return YUDI_VM_ERR_FULL;
    b = &m->bcms[m->num_bcms];
    vm_zero(b, sizeof(*b));
    for (i = 0; i < num_nodes; ++i) {
        for (j = 0; j < m->num_nodes; ++j)
            if (m->nodes[j].node_id == node_ids[i]) break;
        if (j == m->num_nodes) return YUDI_VM_ERR_INPUT;
        b->node_index[i] = j;
    }
    b->name = name;
    b->address = address;
    b->unit = unit;
    /* Stock defaults a zero table scale to 1000; it is not always 1000. */
    b->vote_scale = vote_scale ? vote_scale : 1000;
    /* Linux normalizes command-db width=0 to one at bind time. */
    b->width = width ? width : 1;
    b->vcd = vcd;
    b->enable_mask = enable_mask;
    b->perf_mode_mask = perf_mode_mask;
    b->keepalive = !!keepalive;
    b->keepalive_early = !!keepalive_early;
    b->num_nodes = num_nodes;
    m->num_bcms++;
    return YUDI_VM_OK;
}

int yudi_vm_add_bcm(YudiVmModel *m, const char *name, uint32_t address,
                    uint32_t unit, uint32_t width, uint32_t vcd,
                    uint32_t enable_mask, uint32_t perf_mode_mask,
                    int keepalive, int keepalive_early,
                    const uint32_t *node_ids, unsigned num_nodes)
{
    return yudi_vm_add_bcm_scaled(m, name, address, unit, width, vcd, 0,
                                  enable_mask, perf_mode_mask,
                                  keepalive, keepalive_early,
                                  node_ids, num_nodes);
}

static int request_slot(const YudiVmModel *m, uint32_t client_id,
                        uint32_t node_index)
{
    unsigned i;
    int free_slot = -1;
    for (i = 0; i < YUDI_VM_MAX_REQUESTS; ++i) {
        const YudiVmRequest *r = &m->requests[i];
        if (r->occupied && r->client_id == client_id &&
            r->node_index == node_index)
            return (int)i;
        if (!r->occupied && free_slot < 0) free_slot = (int)i;
    }
    return free_slot;
}

int yudi_vm_request(YudiVmModel *m, uint32_t client_id, uint32_t node_id,
                    uint32_t generation, uint32_t tag,
                    uint32_t avg_kbps, uint32_t peak_kbps)
{
    unsigned node;
    int slot;
    YudiVmRequest *r;
    if (!m || client_id >= YUDI_VM_MAX_CLIENTS ||
        (tag & ~(YUDI_VM_TAG_ALWAYS | YUDI_VM_TAG_PERF_MODE)))
        return YUDI_VM_ERR_INPUT;
    for (node = 0; node < m->num_nodes; ++node)
        if (m->nodes[node].node_id == node_id) break;
    if (node == m->num_nodes) return YUDI_VM_ERR_INPUT;
    if (m->client_generation[client_id] &&
        (generation < m->client_generation[client_id] ||
         (m->client_generation[client_id] == UINT32_MAX && generation == 0)))
        return YUDI_VM_ERR_STALE;
    slot = request_slot(m, client_id, node);
    if (slot < 0) return YUDI_VM_ERR_FULL;
    r = &m->requests[slot];
    if (r->occupied && generation < r->generation) return YUDI_VM_ERR_STALE;
    if (!r->occupied) vm_zero(r, sizeof(*r));
    r->occupied = 1;
    r->client_id = client_id;
    r->node_index = node;
    r->generation = generation;
    r->tag = tag ? tag : YUDI_VM_TAG_ALWAYS;
    r->avg_kbps = avg_kbps;
    r->peak_kbps = peak_kbps;
    m->client_generation[client_id] = generation;
    return YUDI_VM_OK;
}

int yudi_vm_touch_node(YudiVmModel *m, uint32_t node_id)
{
    unsigned i;
    if (!m) return YUDI_VM_ERR_INPUT;
    for (i = 0; i < m->num_nodes; ++i) {
        if (m->nodes[i].node_id == node_id) {
            m->touched[i] = 1;
            return YUDI_VM_OK;
        }
    }
    return YUDI_VM_ERR_INPUT;
}

void yudi_vm_clear_touched(YudiVmModel *m)
{
    if (m) vm_zero(m->touched, sizeof(m->touched));
}

static int aggregate_nodes(YudiVmModel *m, uint64_t sum_avg[YUDI_VM_MAX_NODES][3],
                           uint64_t max_peak[YUDI_VM_MAX_NODES][3],
                           uint8_t perf[YUDI_VM_MAX_NODES][3])
{
    unsigned i, b;
    vm_zero(sum_avg, sizeof(uint64_t) * YUDI_VM_MAX_NODES * 3);
    vm_zero(max_peak, sizeof(uint64_t) * YUDI_VM_MAX_NODES * 3);
    vm_zero(perf, sizeof(uint8_t) * YUDI_VM_MAX_NODES * 3);
    for (i = 0; i < YUDI_VM_MAX_REQUESTS; ++i) {
        const YudiVmRequest *r = &m->requests[i];
        if (!r->occupied) continue;
        for (b = 0; b < YUDI_VM_BUCKETS; ++b) {
            int rc;
            uint64_t peak;
            if (!(r->tag & (1u << b))) continue;
            rc = add_u64(sum_avg[r->node_index][b], r->avg_kbps,
                         &sum_avg[r->node_index][b]);
            if (rc) return rc;
            peak = r->peak_kbps;
            if (peak > max_peak[r->node_index][b])
                max_peak[r->node_index][b] = peak;
            if ((r->tag & YUDI_VM_TAG_PERF_MODE) &&
                (r->avg_kbps || r->peak_kbps))
                perf[r->node_index][b] = 1;
        }
    }
    if (!m->synced_state) {
        for (i = 0; i < m->num_nodes; ++i) {
            const YudiVmNode *n = &m->nodes[i];
            for (b = 0; b < YUDI_VM_BUCKETS; ++b) {
                if (n->init_avg > sum_avg[i][b]) sum_avg[i][b] = n->init_avg;
                if (n->init_peak > max_peak[i][b]) max_peak[i][b] = n->init_peak;
            }
        }
    }
    return YUDI_VM_OK;
}

static int bcm_votes(const YudiVmModel *m, const YudiVmBcm *b, int init,
                     const uint64_t sum_avg[YUDI_VM_MAX_NODES][3],
                     const uint64_t max_peak[YUDI_VM_MAX_NODES][3],
                     const uint8_t perf[YUDI_VM_MAX_NODES][3],
                     uint64_t x[3], uint64_t y[3])
{
    unsigned bucket, i;
    for (bucket = 0; bucket < YUDI_VM_BUCKETS; ++bucket) {
        uint64_t agg_avg = 0, agg_peak = 0, temp, scaled;
        uint64_t vote_x, vote_y;
        uint8_t perf_mode = 0;
        for (i = 0; i < b->num_nodes; ++i) {
            unsigned ni = b->node_index[i];
            const YudiVmNode *n = &m->nodes[ni];
            uint64_t converted;
            uint64_t denominator = (uint64_t)n->buswidth * n->channels;
            if (!denominator || !n->buswidth) return YUDI_VM_ERR_STATE;
            if (mul_u64(sum_avg[ni][bucket], b->width, &temp))
                return YUDI_VM_ERR_OVERFLOW;
            converted = div_min_one(temp, denominator);
            if (converted > agg_avg) agg_avg = converted;
            if (mul_u64(max_peak[ni][bucket], b->width, &temp))
                return YUDI_VM_ERR_OVERFLOW;
            converted = div_min_one(temp, n->buswidth);
            if (converted > agg_peak) agg_peak = converted;
            perf_mode |= perf[ni][bucket];
        }
        if (mul_u64(agg_avg, b->vote_scale, &scaled))
            return YUDI_VM_ERR_OVERFLOW;
        vote_x = div_min_one(scaled, b->unit);
        if (mul_u64(agg_peak, b->vote_scale, &scaled))
            return YUDI_VM_ERR_OVERFLOW;
        vote_y = div_min_one(scaled, b->unit);
        if (b->enable_mask && (vote_x || vote_y)) {
            vote_x = 0;
            vote_y = b->enable_mask;
            if (perf_mode) vote_y |= b->perf_mode_mask;
        }
        x[bucket] = vote_x;
        y[bucket] = vote_y;
    }
    if (b->keepalive || b->keepalive_early) {
        if (init) {
            for (bucket = 0; bucket < YUDI_VM_BUCKETS; ++bucket)
                x[bucket] = y[bucket] = 16000;
        } else if (x[YUDI_VM_BUCKET_AMC] == 0 &&
                   y[YUDI_VM_BUCKET_AMC] == 0) {
            x[YUDI_VM_BUCKET_AMC] = y[YUDI_VM_BUCKET_AMC] = 1;
            x[YUDI_VM_BUCKET_WAKE] = y[YUDI_VM_BUCKET_WAKE] = 1;
        }
    }
    for (bucket = 0; bucket < YUDI_VM_BUCKETS; ++bucket) {
        uint64_t vote_x = x[bucket], vote_y = y[bucket];
        if (vote_x > YUDI_VM_VOTE_MASK) vote_x = YUDI_VM_VOTE_MASK;
        if (vote_y > YUDI_VM_VOTE_MASK) vote_y = YUDI_VM_VOTE_MASK;
        x[bucket] = vote_x;
        y[bucket] = vote_y;
    }
    return YUDI_VM_OK;
}

int yudi_vm_recompute(YudiVmModel *m, int init)
{
    uint64_t (*sum_avg)[YUDI_VM_BUCKETS];
    uint64_t (*max_peak)[YUDI_VM_BUCKETS];
    uint8_t (*perf)[YUDI_VM_BUCKETS];
    uint64_t (*x)[YUDI_VM_BUCKETS];
    uint64_t (*y)[YUDI_VM_BUCKETS];
    unsigned i, b, j;
    int rc;
    if (!m) return YUDI_VM_ERR_INPUT;
    /* Model-private scratch avoids dynamic allocation and cross-instance
     * state. Callers must still serialize requests/recompute with the
     * future unified RSC/voter lock. */
    sum_avg = m->scratch_sum;
    max_peak = m->scratch_peak;
    perf = m->scratch_perf;
    x = m->scratch_x;
    y = m->scratch_y;
    rc = aggregate_nodes(m, sum_avg, max_peak, perf);
    if (rc) {
        m->overflow_count++;
        m->failed_generation++;
        yudi_vm_clear_touched(m);
        return rc;
    }
    for (i = 0; i < m->num_bcms; ++i) {
        rc = bcm_votes(m, &m->bcms[i], init, sum_avg, max_peak, perf, x[i], y[i]);
        if (rc) {
            if (rc == YUDI_VM_ERR_OVERFLOW) m->overflow_count++;
            m->failed_generation++;
            yudi_vm_clear_touched(m);
            return rc;
        }
    }
    /* Publish only after every BCM succeeded. */
    for (i = 0; i < m->num_nodes; ++i)
        for (b = 0; b < YUDI_VM_BUCKETS; ++b) {
            m->nodes[i].sum_avg[b] = sum_avg[i][b];
            m->nodes[i].max_peak[b] = max_peak[i][b];
            m->nodes[i].perf_mode[b] = perf[i][b];
        }
    for (i = 0; i < m->num_bcms; ++i)
        for (b = 0; b < YUDI_VM_BUCKETS; ++b) {
            m->bcms[i].vote_x[b] = x[i][b];
            m->bcms[i].vote_y[b] = y[i][b];
        }
    for (i = 0; i < m->num_bcms; ++i) {
        const YudiVmBcm *bcm = &m->bcms[i];
        for (j = 0; j < bcm->num_nodes; ++j)
            if (m->touched[bcm->node_index[j]]) break;
        if (j == bcm->num_nodes) continue;
        m->ws_queued[i] =
            bcm->vote_x[YUDI_VM_BUCKET_WAKE] != bcm->vote_x[YUDI_VM_BUCKET_SLEEP] ||
            bcm->vote_y[YUDI_VM_BUCKET_WAKE] != bcm->vote_y[YUDI_VM_BUCKET_SLEEP];
    }
    m->recompute_count++;
    return YUDI_VM_OK;
}

int yudi_vm_sync_state(YudiVmModel *m)
{
    unsigned i;
    if (!m) return YUDI_VM_ERR_INPUT;
    m->synced_state = 1;
    for (i = 0; i < m->num_nodes; ++i) {
        m->nodes[i].init_avg = 0;
        m->nodes[i].init_peak = 0;
    }
    return YUDI_VM_OK;
}

int yudi_vm_batch(const YudiVmModel *m, unsigned bucket, uint32_t tcs_wait_mask,
                  YudiVmCmd *cmds, unsigned capacity, unsigned *count)
{
    unsigned order[YUDI_VM_MAX_BCMS];
    unsigned n = 0, i, j;
    unsigned selected[YUDI_VM_MAX_BCMS] = {};
    unsigned needed = 0;
    if (!m || !cmds || !count || bucket >= YUDI_VM_BUCKETS)
        return YUDI_VM_ERR_INPUT;
    /* AMC uses this update's commit_list. WAKE/SLEEP use the persistent
     * ws_list and only BCMs whose wake/sleep votes differ. */
    for (i = 0; i < m->num_bcms; ++i) {
        if (bucket != YUDI_VM_BUCKET_AMC) {
            selected[i] = m->ws_queued[i] != 0;
        } else {
            for (j = 0; j < m->bcms[i].num_nodes; ++j)
                if (m->touched[m->bcms[i].node_index[j]]) break;
            selected[i] = j != m->bcms[i].num_nodes;
        }
        if (selected[i]) ++needed;
    }
    if (capacity < needed || needed > YUDI_VM_MAX_BCMS)
        return YUDI_VM_ERR_FULL;
    /* Insertion sort by VCD preserves registration order for equal VCDs. */
    for (i = 0; i < m->num_bcms; ++i) {
        if (!selected[i]) continue;
        order[n] = i;
        j = n++;
        while (j > 0 && m->bcms[order[j - 1]].vcd > m->bcms[i].vcd) {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = i;
    }
    for (i = 0; i < n; ++i) {
        const YudiVmBcm *b = &m->bcms[order[i]];
        YudiVmCmd *c = &cmds[i];
        uint32_t x = b->vote_x[bucket], y = b->vote_y[bucket];
        int last = i + 1 == n || b->vcd != m->bcms[order[i + 1]].vcd;
        vm_zero(c, sizeof(*c));
        c->address = b->address;
        c->vcd = (uint8_t)b->vcd;
        /* The current reduced ledger models voter 0 (apps) only. */
        c->voter_index = 0;
        c->x = x;
        c->y = y;
        c->valid = (x || y);
        c->commit = last;
        c->wait = last && !!(tcs_wait_mask & (1u << bucket));
        c->data = (c->valid ? (1u << 29) : 0) |
                  (c->commit ? (1u << 30) : 0) |
                  ((x & YUDI_VM_VOTE_MASK) << 14) |
                  (y & YUDI_VM_VOTE_MASK);
    }
    *count = n;
    return YUDI_VM_OK;
}
