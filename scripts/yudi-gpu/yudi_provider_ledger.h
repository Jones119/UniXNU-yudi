/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Provider-neutral client/path request ledger and evidence generations.
 * This module has no XNU IOKit binding, MMIO, RPMh transport or send path. */
#ifndef YUDI_PROVIDER_LEDGER_H
#define YUDI_PROVIDER_LEDGER_H

#include <stdint.h>
#include "yudi_voter_model.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_PL_MAX_CLIENTS = YUDI_VM_MAX_CLIENTS,
    YUDI_PL_VOTER_UNBOUND = UINT32_MAX,
    YUDI_PL_TAG_AMC = YUDI_VM_TAG_AMC,
    YUDI_PL_TAG_WAKE = YUDI_VM_TAG_WAKE,
    YUDI_PL_TAG_SLEEP = YUDI_VM_TAG_SLEEP,
    YUDI_PL_TAG_ACTIVE_ONLY = YUDI_VM_TAG_ACTIVE_ONLY,
    YUDI_PL_TAG_ALWAYS = YUDI_VM_TAG_ALWAYS,
    YUDI_PL_TAG_PERF = YUDI_VM_TAG_PERF_MODE,
};

enum {
    YUDI_PL_OK = 0,
    YUDI_PL_ERR_INPUT = -30,
    YUDI_PL_ERR_FULL = -31,
    YUDI_PL_ERR_STALE = -32,
    YUDI_PL_ERR_FLOOR = -33,
    YUDI_PL_ERR_STATE = -34,
    YUDI_PL_ERR_EVIDENCE = -35,
};

typedef enum {
    YUDI_PL_FLOOR_UNKNOWN = 0,
    YUDI_PL_FLOOR_EXPLICIT_ZERO = 1,
    YUDI_PL_FLOOR_OBSERVED = 2,
    YUDI_PL_FLOOR_RELEASED = 3,
} YudiPlFloorProvenance;

typedef struct {
    uint32_t node_id, channels, buswidth;
    uint32_t floor_read_sequence;
    uint8_t floor_provenance, floor_runtime_observed;
} YudiPlNodeMeta;

typedef struct {
    uint32_t client_id, voter_index, tag;
    const char *dev_name;
    const char *path_name;
    uint8_t occupied;
} YudiPlClient;

typedef struct {
    uint32_t src_id, dst_id, node_id;
} YudiPlPath;

typedef struct {
    uint32_t generation, avg_kbps, peak_kbps;
    uint8_t active;
} YudiPlRequest;

typedef struct {
    uint32_t client_id, generation;
    YudiPlPath path;
    uint32_t tag, avg_kbps, peak_kbps;
    uint8_t occupied, active, synced;
} YudiPlRequestRecord;

typedef enum {
    YUDI_PL_FRESH_UNKNOWN = 0,
    YUDI_PL_FRESH_READ_STABLE_ONLY = 1,
    YUDI_PL_FRESH_CURRENT = 2,
} YudiPlFreshness;

typedef enum {
    YUDI_PL_COMPLETION_UNKNOWN = 0,
    YUDI_PL_COMPLETION_COMPLETE = 1,
    YUDI_PL_COMPLETION_RETAINED = 2,
} YudiPlCompletion;

typedef struct {
    uint8_t boot_session[16];
    uint32_t read_sequence;
    uint32_t voter_index;
    uint32_t ledger_generation, observed_generation, rsc_generation;
    uint8_t rsc_generation_valid;
    uint8_t ownership_current, unified_lock_held, cross_voter_order_valid;
    uint8_t freshness, completion;
} YudiPlPlatformEvidence;

typedef struct {
    uint32_t recompute_generation, synced_generation, rsc_generation;
    uint8_t all_clients_current, current_shared_aggregate;
    uint8_t topology_complete, candidate_dirty, rsc_generation_valid;
    uint8_t runtime_floors_current;
    uint8_t send_allowed; /* Always zero: no transport or commit permission. */
} YudiPlAggregate;

/* Host sizeof is 198328 bytes for this layout: do not place on a small XNU
 * kernel stack; allocate static or heap storage and protect it with the future
 * unified lock. The current
 * lease key is (client_id,path.node_id), matching one aggregate request per
 * client/node. src/dst path metadata may be recorded, but multiple distinct
 * paths from one client to the same destination node are not summed as
 * independent requests in this reduced API; extend the key before supporting
 * that provider semantics. */
typedef struct {
    YudiVmModel model;
    YudiPlNodeMeta nodes[YUDI_VM_MAX_NODES];
    YudiPlClient clients[YUDI_PL_MAX_CLIENTS];
    YudiPlRequestRecord requests[YUDI_VM_MAX_REQUESTS];
    unsigned num_nodes, num_clients;
    uint32_t recompute_generation, synced_generation, rsc_generation;
    uint32_t voter_index;
    uint8_t boot_session[16];
    uint32_t session_bound, last_evidence_sequence;
    uint8_t all_clients_current, census_shared_asserted;
    uint8_t current_shared_aggregate;
    uint8_t topology_complete, candidate_dirty, rsc_generation_valid;
} YudiProviderLedger;

int yudi_pl_init(YudiProviderLedger *);
int yudi_pl_bind_session(YudiProviderLedger *, const uint8_t session[16]);
int yudi_pl_invalidate_sync(YudiProviderLedger *);
int yudi_pl_revoke_floor_read(YudiProviderLedger *, uint32_t node_id,
                              uint32_t sequence);
unsigned yudi_pl_runtime_floors_current(const YudiProviderLedger *);
int yudi_pl_add_node(YudiProviderLedger *, uint32_t node_id,
                     uint32_t channels, uint32_t buswidth,
                     unsigned floor_provenance);
int yudi_pl_floor_runtime_observed(YudiProviderLedger *, uint32_t node_id,
                                   unsigned observed);
int yudi_pl_set_topology_complete(YudiProviderLedger *, unsigned complete);
/* Call only after the caller has evidence that the real global sync/release
 * transition occurred. This offline function only models floor release; it
 * does not observe XNU or invoke p->set. */
int yudi_pl_sync_state(YudiProviderLedger *);
/* read_sequence must come from a real observation path; sequence0 is not
 * evidence. This pure API does not itself read XNU or stock Linux. */
int yudi_pl_set_observed_floor(YudiProviderLedger *, uint32_t node_id,
                               uint64_t avg, uint64_t peak,
                               uint32_t read_sequence);
int yudi_pl_bind_voter(YudiProviderLedger *, uint32_t voter_index);
int yudi_pl_add_bcm_scaled(YudiProviderLedger *, const char *name,
                           uint32_t address, uint32_t unit, uint32_t width,
                           uint32_t vcd, uint32_t vote_scale,
                           uint32_t enable_mask, uint32_t perf_mode_mask,
                           int keepalive, int keepalive_early,
                           const uint32_t *node_ids, unsigned num_nodes);
int yudi_pl_add_bcm(YudiProviderLedger *, const char *name, uint32_t address,
                    uint32_t unit, uint32_t width, uint32_t vcd,
                    uint32_t enable_mask, uint32_t perf_mode_mask,
                    int keepalive, int keepalive_early,
                    const uint32_t *node_ids, unsigned num_nodes);
int yudi_pl_add_client(YudiProviderLedger *, const YudiPlClient *);
int yudi_pl_request(YudiProviderLedger *, uint32_t client_id,
                    const YudiPlPath *, const YudiPlRequest *);
int yudi_pl_set_census(YudiProviderLedger *, unsigned all_current,
                       unsigned current_shared_aggregate);
int yudi_pl_recompute(YudiProviderLedger *, YudiPlAggregate *);
int yudi_pl_observe_commit(YudiProviderLedger *,
                           const YudiPlPlatformEvidence *);
int yudi_pl_snapshot_aggregate(const YudiProviderLedger *, YudiPlAggregate *);

#ifdef __cplusplus
}
#endif
#endif
