/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure offline model of the fixed stock qcom ICC/BCM aggregation semantics.
 * There is no MMIO, RPMh transport, ownership proof or send path here. */
#ifndef YUDI_VOTER_MODEL_H
#define YUDI_VOTER_MODEL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_VM_BUCKET_AMC = 0,
    YUDI_VM_BUCKET_WAKE = 1,
    YUDI_VM_BUCKET_SLEEP = 2,
    YUDI_VM_BUCKETS = 3,
    YUDI_VM_TAG_AMC = 1u << YUDI_VM_BUCKET_AMC,
    YUDI_VM_TAG_WAKE = 1u << YUDI_VM_BUCKET_WAKE,
    YUDI_VM_TAG_SLEEP = 1u << YUDI_VM_BUCKET_SLEEP,
    YUDI_VM_TAG_ACTIVE_ONLY = YUDI_VM_TAG_AMC | YUDI_VM_TAG_WAKE,
    YUDI_VM_TAG_ALWAYS = YUDI_VM_TAG_AMC | YUDI_VM_TAG_WAKE |
                         YUDI_VM_TAG_SLEEP,
    YUDI_VM_TAG_PERF_MODE = 1u << 3,
    YUDI_VM_MAX_CLIENTS = 16,
    YUDI_VM_MAX_NODES = 160,
    YUDI_VM_MAX_BCMS = 24,
    YUDI_VM_MAX_NODES_PER_BCM = 55,
    YUDI_VM_MAX_REQUESTS = YUDI_VM_MAX_CLIENTS * YUDI_VM_MAX_NODES,
    YUDI_VM_VOTE_MASK = 0x3fffu,
    /* This model deliberately has no send permission or transport. */
    YUDI_VM_SEND_ALLOWED = 0,
};

enum {
    YUDI_VM_OK = 0,
    YUDI_VM_ERR_INPUT = -1,
    YUDI_VM_ERR_FULL = -2,
    YUDI_VM_ERR_STALE = -3,
    YUDI_VM_ERR_OVERFLOW = -4,
    YUDI_VM_ERR_STATE = -5,
};

typedef struct {
    uint32_t node_id, channels, buswidth;
    uint64_t init_avg, init_peak;
    uint64_t sum_avg[YUDI_VM_BUCKETS];
    uint64_t max_peak[YUDI_VM_BUCKETS];
    uint8_t perf_mode[YUDI_VM_BUCKETS];
} YudiVmNode;

typedef struct {
    const char *name;
    uint32_t address, unit, vote_scale;
    uint32_t width, vcd;
    uint32_t enable_mask, perf_mode_mask;
    uint8_t keepalive, keepalive_early;
    uint32_t vote_x[YUDI_VM_BUCKETS];
    uint32_t vote_y[YUDI_VM_BUCKETS];
    uint32_t node_index[YUDI_VM_MAX_NODES_PER_BCM];
    unsigned num_nodes;
} YudiVmBcm;

typedef struct {
    uint32_t client_id, node_index, generation;
    uint32_t tag, avg_kbps, peak_kbps;
    uint8_t occupied;
} YudiVmRequest;

typedef struct {
    YudiVmNode nodes[YUDI_VM_MAX_NODES];
    YudiVmBcm bcms[YUDI_VM_MAX_BCMS];
    YudiVmRequest requests[YUDI_VM_MAX_REQUESTS];
    unsigned num_nodes, num_bcms;
    uint8_t touched[YUDI_VM_MAX_NODES];
    uint8_t ws_queued[YUDI_VM_MAX_BCMS];
    uint8_t synced_state;
    uint64_t recompute_count, overflow_count;
    uint32_t failed_generation;
    uint32_t client_generation[YUDI_VM_MAX_CLIENTS];
    /* Private scratch storage; no file-global state between instances. */
    uint64_t scratch_sum[YUDI_VM_MAX_NODES][YUDI_VM_BUCKETS];
    uint64_t scratch_peak[YUDI_VM_MAX_NODES][YUDI_VM_BUCKETS];
    uint64_t scratch_x[YUDI_VM_MAX_BCMS][YUDI_VM_BUCKETS];
    uint64_t scratch_y[YUDI_VM_MAX_BCMS][YUDI_VM_BUCKETS];
    uint8_t scratch_perf[YUDI_VM_MAX_NODES][YUDI_VM_BUCKETS];
} YudiVmModel;

typedef struct {
    uint32_t address, x, y, data;
    uint8_t commit, wait, valid, vcd;
    uint8_t voter_index;
} YudiVmCmd;

int yudi_vm_init(YudiVmModel *);
int yudi_vm_add_node(YudiVmModel *, uint32_t node_id, uint32_t channels,
                     uint32_t buswidth, uint64_t init_avg, uint64_t init_peak);
int yudi_vm_add_bcm_scaled(YudiVmModel *, const char *name, uint32_t address,
                           uint32_t unit, uint32_t width, uint32_t vcd,
                           uint32_t vote_scale,
                           uint32_t enable_mask, uint32_t perf_mode_mask,
                           int keepalive, int keepalive_early,
                           const uint32_t *node_ids, unsigned num_nodes);
int yudi_vm_add_bcm(YudiVmModel *, const char *name, uint32_t address,
                    uint32_t unit, uint32_t width, uint32_t vcd,
                    uint32_t enable_mask, uint32_t perf_mode_mask,
                    int keepalive, int keepalive_early,
                    const uint32_t *node_ids, unsigned num_nodes);

/* Upsert one client/node request. Generation is a client-wide epoch shared by
 * all of that client's nodes, not an independent value per node. Repeating the
 * current generation replaces a request; an older one fails. A zero tag means
 * YUDI_VM_TAG_ALWAYS, matching stock qcom_icc_aggregate. */
int yudi_vm_request(YudiVmModel *, uint32_t client_id, uint32_t node_id,
                    uint32_t generation, uint32_t tag,
                    uint32_t avg_kbps, uint32_t peak_kbps);

/* Recompute all nodes from the request ledger and atomically publish BCM
 * votes. On arithmetic overflow the previous published votes are retained. */
int yudi_vm_recompute(YudiVmModel *, int init);

/* Model the core icc_sync_state() floor release for this voter only. It clears
 * init_avg/init_peak once and performs no p->set(), MMIO or RPMh operation. */
int yudi_vm_sync_state(YudiVmModel *);

/* Mark/clear nodes whose BCMs enter this commit_list, corresponding to
 * qcom_icc_pre_aggregate() before a path update. */
int yudi_vm_touch_node(YudiVmModel *, uint32_t node_id);
void yudi_vm_clear_touched(YudiVmModel *);

/* Produce an offline, non-sendable sorted command template. tcs_wait_mask
 * uses YUDI_VM_TAG_* bits (apps default ACTIVE_ONLY; display supplied in FDT). */
int yudi_vm_batch(const YudiVmModel *, unsigned bucket, uint32_t tcs_wait_mask,
                  YudiVmCmd *cmds, unsigned capacity, unsigned *count);

#ifdef __cplusplus
}
#endif
#endif
