// Host tests for the non-sendable shared BCM request/aggregation model.
#include "yudi_voter_model.h"
#include <assert.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static void setup_sh0(YudiVmModel *m)
{
    uint32_t nodes[1] = {565};
    assert(yudi_vm_init(m) == 0);
    assert(yudi_vm_add_node(m, 565, 4, 16, 0, 0) == 0);
    assert(yudi_vm_add_bcm(m, "SH0", 0x50004, 4200000, 64, 1,
                           0, 0, 0, 0, nodes, 1) == 0);
}

static void test_ab_sum_ib_max_and_generation(void)
{
    YudiVmModel m;
    setup_sh0(&m);
    assert(yudi_vm_request(&m, 0, 565, 1, YUDI_VM_TAG_AMC,
                            120000, 781250) == 0);
    assert(yudi_vm_request(&m, 1, 565, 2, YUDI_VM_TAG_AMC,
                            300000, 900000) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.nodes[0].sum_avg[0] == 420000);
    assert(m.nodes[0].max_peak[0] == 900000);
    assert(m.bcms[0].vote_x[0] == 100);
    assert(m.bcms[0].vote_y[0] == 857);
    assert(m.bcms[0].vote_x[1] == 0);

    /* Repeating the current epoch replaces the request; older epochs fail. */
    assert(yudi_vm_request(&m, 0, 565, 2, YUDI_VM_TAG_AMC,
                           120000, 781250) == 0);
    assert(yudi_vm_request(&m, 0, 565, 0, YUDI_VM_TAG_AMC,
                           999999, 999999) == YUDI_VM_ERR_STALE);
    assert(yudi_vm_request(&m, 0, 565, UINT32_MAX, YUDI_VM_TAG_AMC,
                           120000, 781250) == 0);
    assert(yudi_vm_request(&m, 0, 565, 0, YUDI_VM_TAG_AMC,
                           999999, 999999) == YUDI_VM_ERR_STALE);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.nodes[0].sum_avg[0] == 420000);

    assert(yudi_vm_request(&m, 1, 565, 3, YUDI_VM_TAG_AMC,
                           0, 0) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.nodes[0].sum_avg[0] == 120000);
    assert(m.nodes[0].max_peak[0] == 781250);
}

static void test_generation_epoch_is_client_wide_across_nodes(void)
{
    YudiVmModel m;
    setup_sh0(&m);
    assert(yudi_vm_add_node(&m, 566, 4, 16, 0, 0) == 0);
    assert(yudi_vm_request(&m, 0, 565, 100, YUDI_VM_TAG_AMC,
                           1, 1) == 0);
    assert(yudi_vm_request(&m, 0, 566, 1, YUDI_VM_TAG_AMC,
                           9, 9) == YUDI_VM_ERR_STALE);
    assert(m.requests[0].occupied && m.requests[0].node_index == 0);
    assert(yudi_vm_request(&m, 0, 566, 100, YUDI_VM_TAG_AMC,
                           2, 2) == 0);
    assert(yudi_vm_request(&m, 0, 565, 100, YUDI_VM_TAG_AMC,
                           3, 3) == 0);
    assert(yudi_vm_request(&m, 0, 566, 99, YUDI_VM_TAG_AMC,
                           9, 9) == YUDI_VM_ERR_STALE);
    assert(yudi_vm_request(&m, 1, 566, 1, YUDI_VM_TAG_AMC,
                           4, 4) == 0);
}

static void test_per_bcm_vote_scale(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {1};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm_scaled(&m, "SCALED", 0x10, 1000, 1, 0,
                                  500, 0, 0, 0, 0, nodes, 1) == 0);
    assert(m.bcms[0].vote_scale == 500);
    assert(yudi_vm_request(&m, 0, 1, 1, YUDI_VM_TAG_AMC,
                           8000, 8000) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    /* width=1, channels*buswidth=8: temp=1000; *500/1000=500. */
    assert(m.bcms[0].vote_x[0] == 500);
    assert(m.bcms[0].vote_y[0] == 500);
    assert(yudi_vm_add_bcm(&m, "DEFAULT", 0x20, 1000, 1, 1,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(m.bcms[1].vote_scale == 1000);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[1].vote_x[0] == 1000);
}

static void test_tags_default_always_and_perf(void)
{
    YudiVmModel m;
    setup_sh0(&m);
    assert(yudi_vm_request(&m, 2, 565, 1,
                           YUDI_VM_TAG_AMC | YUDI_VM_TAG_PERF_MODE,
                           1, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.nodes[0].perf_mode[0] == 1);
    assert(yudi_vm_request(&m, 2, 565, 2, YUDI_VM_TAG_AMC,
                           0, 0) == 0);
    assert(yudi_vm_request(&m, 0, 565, 1,
                           YUDI_VM_TAG_ACTIVE_ONLY | YUDI_VM_TAG_PERF_MODE,
                           120000, 120000) == 0);
    assert(yudi_vm_request(&m, 1, 565, 1, 0, 1000, 1000) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.nodes[0].sum_avg[0] == 121000);
    assert(m.nodes[0].sum_avg[1] == 121000);
    assert(m.nodes[0].sum_avg[2] == 1000);
    assert(m.nodes[0].perf_mode[0] == 1);
    assert(m.nodes[0].perf_mode[1] == 1);
    assert(m.nodes[0].perf_mode[2] == 0);
    assert(yudi_vm_request(&m, 0, 565, 2,
                           YUDI_VM_TAG_SLEEP | YUDI_VM_TAG_PERF_MODE,
                           1, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.nodes[0].perf_mode[0] == 0);
    assert(m.nodes[0].perf_mode[2] == 1);
}

static void test_floor_applies_to_every_bucket(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {512};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 512, 4, 4, 140000, 200000) == 0);
    assert(yudi_vm_add_bcm(&m, "MC0", 0x50000, 3200000, 16, 0,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_request(&m, 0, 512, 1, YUDI_VM_TAG_AMC,
                            1, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    for (unsigned b = 0; b < YUDI_VM_BUCKETS; ++b) {
        assert(m.nodes[0].sum_avg[b] == 140000);
        assert(m.nodes[0].max_peak[b] == 200000);
    }
    /* 140000*16/(4*4)=140000 KB/s; *1000/3200000=43. */
    assert(m.bcms[0].vote_x[YUDI_VM_BUCKET_SLEEP] == 43);
    /* peak uses buswidth only: 200000*16/4=800000; *1000/3200000=250. */
    assert(m.bcms[0].vote_y[YUDI_VM_BUCKET_SLEEP] == 250);

    assert(yudi_vm_sync_state(&m) == 0);
    assert(m.synced_state == 1);
    assert(m.nodes[0].init_avg == 0 && m.nodes[0].init_peak == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    for (unsigned b = 0; b < YUDI_VM_BUCKETS; ++b) {
        uint64_t expected_avg = b == YUDI_VM_BUCKET_AMC ? 1 : 0;
        uint64_t expected_peak = b == YUDI_VM_BUCKET_AMC ? 1 : 0;
        assert(m.nodes[0].sum_avg[b] == expected_avg);
        assert(m.nodes[0].max_peak[b] == expected_peak);
    }
    assert(yudi_vm_sync_state(&m) == 0);
    assert(m.synced_state == 1);
}

static void test_bcm_takes_max_across_nodes_not_sum(void)
{
    YudiVmModel m;
    uint32_t nodes[2] = {565, 566};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 565, 4, 16, 0, 0) == 0);
    assert(yudi_vm_add_node(&m, 566, 4, 16, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "SH0", 0x50004, 4200000, 64, 1,
                           0, 0, 0, 0, nodes, 2) == 0);
    assert(yudi_vm_request(&m, 0, 565, 1, 7, 120000, 0) == 0);
    assert(yudi_vm_request(&m, 1, 566, 1, 7, 600000, 0) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    /* 600000 gives 142 after conversion; not 28+142=170. */
    assert(m.bcms[0].vote_x[0] == 142);
}

static void test_acv_width_zero_enable_and_perf_masks(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {512};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 512, 4, 4, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "ACV", 0x50058, 1, 0, 11,
                           8, 16, 0, 0, nodes, 1) == 0);
    assert(m.bcms[0].width == 1);
    assert(yudi_vm_request(&m, 0, 512, 1, 15, 1, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[0].vote_x[0] == 0);
    assert(m.bcms[0].vote_y[0] == 24);
    assert(m.bcms[0].vote_y[2] == 24);
    assert(yudi_vm_request(&m, 0, 512, 2, 7, 0, 0) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[0].vote_x[0] == 0 && m.bcms[0].vote_y[0] == 0);
}

static void test_keepalive_early_and_late_rules(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {1};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "KEEP", 0x10, 1000, 1, 0,
                           0, 0, 1, 1, nodes, 1) == 0);
    assert(yudi_vm_recompute(&m, 1) == 0);
    for (unsigned b = 0; b < 3; ++b) {
        assert(m.bcms[0].vote_x[b] == 16000);
        assert(m.bcms[0].vote_y[b] == 16000);
    }
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[0].vote_x[0] == 1 && m.bcms[0].vote_y[0] == 1);
    assert(m.bcms[0].vote_x[1] == 1 && m.bcms[0].vote_y[1] == 1);
    assert(m.bcms[0].vote_x[2] == 0 && m.bcms[0].vote_y[2] == 0);

    /* Once AMC is nonzero, late keepalive does not force WAKE/SLEEP to 1. */
    assert(yudi_vm_request(&m, 0, 1, 1, YUDI_VM_TAG_AMC,
                            8000, 8000) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[0].vote_x[0] != 0);
    assert(m.bcms[0].vote_x[1] == 0);
    assert(m.bcms[0].vote_y[1] == 0);
}

static void test_overflow_retains_previous_generation(void)
{
    YudiVmModel m;
    setup_sh0(&m);
    assert(yudi_vm_request(&m, 0, 565, 1, 7, 100, 100) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    uint32_t previous_x = m.bcms[0].vote_x[0];
    uint64_t previous_sum = m.nodes[0].sum_avg[0];
    assert(yudi_vm_request(&m, 1, 565, 1, 7, UINT32_MAX, 0) == 0);
    assert(yudi_vm_request(&m, 2, 565, 1, 7, UINT32_MAX, 0) == 0);
    assert(yudi_vm_request(&m, 3, 565, 1, 7, UINT32_MAX, 0) == 0);
    /* Three u32 values still fit u64; force overflow through a huge floor. */
    m.nodes[0].init_avg = UINT64_MAX;
    assert(yudi_vm_recompute(&m, 0) == YUDI_VM_ERR_OVERFLOW);
    assert(m.bcms[0].vote_x[0] == previous_x);
    assert(m.nodes[0].sum_avg[0] == previous_sum); /* previous complete generation */
}

static void test_vcd_batch_commit_wait_validity_and_clamp(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {1};
    YudiVmCmd cmds[YUDI_VM_MAX_BCMS];
    unsigned count = 99;
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "V2", 0x20, 1, 1, 2,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_add_bcm(&m, "V0A", 0x0a, 1, 1, 0,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_add_bcm(&m, "V0B", 0x0b, 1, 1, 0,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_add_bcm(&m, "V1", 0x10, 1, 1, 1,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_request(&m, 0, 1, 1, 7, 100, 0) == 0);
    assert(yudi_vm_touch_node(&m, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(yudi_vm_batch(&m, YUDI_VM_BUCKET_AMC, YUDI_VM_TAG_ACTIVE_ONLY,
                         cmds, YUDI_VM_MAX_BCMS, &count) == 0);
    assert(count == 4);
    assert(cmds[0].address == 0x0a && cmds[1].address == 0x0b);
    assert(cmds[2].address == 0x10 && cmds[3].address == 0x20);
    assert(cmds[0].commit == 0 && cmds[1].commit == 1);
    assert(cmds[2].commit == 1 && cmds[3].commit == 1);
    assert(cmds[0].wait == 0 && cmds[1].wait == 1);
    assert(cmds[2].wait == 1 && cmds[3].wait == 1);
    assert(cmds[0].valid == 1 && cmds[0].data != 0);
    assert(YUDI_VM_SEND_ALLOWED == 0);

    assert(yudi_vm_request(&m, 0, 1, 2, YUDI_VM_TAG_SLEEP,
                            0, 0) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(yudi_vm_batch(&m, YUDI_VM_BUCKET_SLEEP, YUDI_VM_TAG_ACTIVE_ONLY,
                         cmds, YUDI_VM_MAX_BCMS, &count) == 0);
    assert(count == 0); /* WAKE and SLEEP are equal: stock removes ws_list. */
    assert(yudi_vm_request(&m, 0, 1, 3, YUDI_VM_TAG_AMC | YUDI_VM_TAG_WAKE,
                            100, 0) == 0);
    assert(yudi_vm_touch_node(&m, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.ws_queued[1] == 1);
    assert(yudi_vm_batch(&m, YUDI_VM_BUCKET_SLEEP, YUDI_VM_TAG_ACTIVE_ONLY,
                         cmds, YUDI_VM_MAX_BCMS, &count) == 0);
    assert(count == 4);
    assert(cmds[0].valid == 0 && cmds[0].x == 0);
    assert(cmds[1].valid == 0 && cmds[1].x == 0);
    assert(cmds[2].valid == 0 && cmds[2].x == 0);
    assert(cmds[3].valid == 0 && cmds[3].x == 0);

    /* A small nonzero request is never rounded down to zero. */
    assert(yudi_vm_request(&m, 0, 1, 3, YUDI_VM_TAG_AMC, 1, 0) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[1].vote_x[0] == 1000);
}

static void test_large_vote_clamps_before_narrowing(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {1};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 1, UINT64_C(4294967396), 0) == 0);
    assert(yudi_vm_add_bcm(&m, "WIDE", 0x10, 1000, 1, 0,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[0].vote_x[0] == YUDI_VM_VOTE_MASK);
}

static void test_failed_recompute_keeps_all_bcms_old(void)
{
    YudiVmModel m;
    uint32_t nodes[2] = {1, 2};
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_node(&m, 2, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "GOOD", 0x10, 1000, 1, 0,
                           0, 0, 0, 0, &nodes[0], 1) == 0);
    assert(yudi_vm_add_bcm(&m, "BAD", 0x20, 1, 1, 1,
                           0, 0, 0, 0, &nodes[1], 1) == 0);
    assert(yudi_vm_request(&m, 0, 1, 1, 7, 100, 0) == 0);
    assert(yudi_vm_request(&m, 0, 2, 1, 7, 100, 0) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    uint32_t old_good = m.bcms[0].vote_x[0];
    assert(old_good != 0);
    m.nodes[1].init_avg = UINT64_MAX;
    assert(yudi_vm_request(&m, 0, 1, 2, 7, 900, 0) == 0);
    assert(yudi_vm_request(&m, 0, 2, 2, 7, 900, 0) == 0);
    assert(yudi_vm_touch_node(&m, 1) == 0);
    assert(yudi_vm_touch_node(&m, 2) == 0);
    assert(yudi_vm_recompute(&m, 0) == YUDI_VM_ERR_OVERFLOW);
    assert(m.bcms[0].vote_x[0] == old_good);
    assert(m.nodes[0].sum_avg[0] == 100);
    assert(m.touched[0] == 0 && m.touched[1] == 0);
    assert(m.requests[0].generation == 2); /* request ledger is mutable, published votes are not */
}

static void test_geometry_wraparound_and_model_instances_are_independent(void)
{
    YudiVmModel a, b;
    uint32_t nodes[1] = {1};
    assert(yudi_vm_init(&a) == 0);
    assert(yudi_vm_init(&b) == 0);
    assert(yudi_vm_add_node(&a, 1, UINT32_MAX, UINT32_MAX, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&a, "HUGE", 0x10, 1, 1, 0,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_request(&a, 0, 1, 1, 7, UINT32_MAX, UINT32_MAX) == 0);
    assert(yudi_vm_recompute(&a, 0) == 0);
    assert(a.nodes[0].sum_avg[0] == UINT32_MAX);
    assert(a.bcms[0].vote_x[0] == 1000);
    assert(a.failed_generation == 0);
    assert(b.recompute_count == 0 && b.failed_generation == 0);
    assert(yudi_vm_add_node(&b, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&b, "B", 0x10, 1000, 1, 0,
                           0, 0, 0, 0, nodes, 1) == 0);
    assert(yudi_vm_request(&b, 0, 1, 1, 7, 100, 0) == 0);
    assert(yudi_vm_recompute(&b, 0) == 0);
    assert(b.bcms[0].vote_x[0] == 12);
    assert(a.recompute_count == 1);
    assert(a.bcms[0].vote_x[0] == 1000);
}

static void test_batch_only_contains_touched_path_nodes(void)
{
    YudiVmModel m;
    uint32_t nodes[2] = {1, 2};
    YudiVmCmd cmds[2];
    unsigned count = 0;
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_node(&m, 2, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "A", 0x10, 1000, 1, 0,
                           0, 0, 0, 0, &nodes[0], 1) == 0);
    assert(yudi_vm_add_bcm(&m, "B", 0x20, 1000, 1, 1,
                           0, 0, 0, 0, &nodes[1], 1) == 0);
    assert(yudi_vm_request(&m, 0, 1, 1, 7, 100, 0) == 0);
    assert(yudi_vm_touch_node(&m, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(yudi_vm_batch(&m, 0, 1, cmds, 2, &count) == 0);
    assert(count == 1 && cmds[0].address == 0x10 && cmds[0].commit == 1);
    assert(yudi_vm_touch_node(&m, 2) == 0);
    assert(yudi_vm_batch(&m, 0, 1, cmds, 2, &count) == 0);
    assert(count == 2 && cmds[0].address == 0x10 && cmds[1].address == 0x20);
    yudi_vm_clear_touched(&m);
    assert(yudi_vm_batch(&m, 0, 1, cmds, 2, &count) == 0);
    assert(count == 0);
    assert(yudi_vm_touch_node(&m, 999) == YUDI_VM_ERR_INPUT);
}

static void test_real_gpu_path_vectors_are_contributions_only(void)
{
    YudiVmModel m;
    uint32_t llcc[1] = {21}, ebi[1] = {512};
    YudiVmCmd cmds[3];
    unsigned count = 0;
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 21, 4, 16, 0, 0) == 0);
    assert(yudi_vm_add_node(&m, 512, 4, 4, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "SH0", 0x50004, 4200000, 64, 1,
                           0, 0, 0, 0, llcc, 1) == 0);
    assert(yudi_vm_add_bcm(&m, "MC0", 0x50000, 3200000, 16, 0,
                           0, 0, 0, 0, ebi, 1) == 0);
    assert(yudi_vm_add_bcm(&m, "ACV", 0x50058, 1, 0, 11,
                           8, 16, 0, 0, ebi, 1) == 0);
    assert(yudi_vm_request(&m, 0, 21, 1, YUDI_VM_TAG_ACTIVE_ONLY,
                           0, 781250) == 0);
    assert(yudi_vm_request(&m, 0, 512, 1, YUDI_VM_TAG_ACTIVE_ONLY,
                           0, 781250) == 0);
    assert(yudi_vm_touch_node(&m, 21) == 0);
    assert(yudi_vm_touch_node(&m, 512) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.bcms[0].vote_y[0] == 744);
    assert(m.bcms[1].vote_y[0] == 976);
    assert(m.bcms[2].vote_y[0] == 8);
    assert(yudi_vm_batch(&m, 0, YUDI_VM_TAG_ACTIVE_ONLY, cmds, 3, &count) == 0);
    assert(count == 3);
    assert(cmds[0].address == 0x50000 && cmds[0].y == 976);
    assert(cmds[1].address == 0x50004 && cmds[1].y == 744);
    assert(cmds[2].address == 0x50058 && cmds[2].y == 8);
}

static void test_full_waipio_capacity_and_55_node_fanout(void)
{
    YudiVmModel m;
    uint32_t fanout[55];
    uint32_t one[24];
    char names[24][16];

    assert(YUDI_VM_MAX_NODES >= 150);
    assert(YUDI_VM_MAX_BCMS >= 24);
    assert(YUDI_VM_MAX_NODES_PER_BCM >= 55);

    assert(yudi_vm_init(&m) == 0);
    for (unsigned i = 0; i < 150; ++i) {
        assert(yudi_vm_add_node(&m, i + 1, 1, 8, 0, 0) == 0);
        assert(yudi_vm_request(&m, 0, i + 1, 1, YUDI_VM_TAG_AMC,
                               1000, 1000) == 0);
    }
    for (unsigned i = 0; i < 55; ++i) fanout[i] = i + 1;
    for (unsigned i = 0; i < 24; ++i) {
        one[i] = i + 1;
        snprintf(names[i], sizeof(names[i]), "BCM%u", i);
        if (i == 0) {
            assert(yudi_vm_add_bcm(&m, names[i], 0x100 + i, 1000, 8, i,
                                   0, 0, 0, 0, fanout, 55) == 0);
        } else {
            assert(yudi_vm_add_bcm(&m, names[i], 0x100 + i, 1000, 8, i,
                                   0, 0, 0, 0, &one[i], 1) == 0);
        }
    }
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(m.num_nodes == 150 && m.num_bcms == 24);
    assert(m.bcms[0].num_nodes == 55);
    for (unsigned i = 0; i < 55; ++i)
        assert(m.bcms[0].node_index[i] == i);
    assert(m.bcms[0].vote_x[0] == 1000);
    assert(m.bcms[0].vote_y[0] == 1000);
    assert(m.recompute_count == 1);
}

static void test_batch_can_export_all_24_for_txn_segmentation(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {1};
    YudiVmCmd cmds[YUDI_VM_MAX_BCMS];
    unsigned count = 0;

    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    for (unsigned i = 0; i < 24; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "B%u", i);
        assert(yudi_vm_add_bcm(&m, name, 0x100 + i, 1000, 8, i,
                               0, 0, 0, 0, nodes, 1) == 0);
    }
    assert(yudi_vm_request(&m, 0, 1, 1, YUDI_VM_TAG_AMC, 100, 0) == 0);
    assert(yudi_vm_touch_node(&m, 1) == 0);
    assert(yudi_vm_recompute(&m, 0) == 0);
    assert(yudi_vm_batch(&m, YUDI_VM_BUCKET_AMC, YUDI_VM_TAG_ACTIVE_ONLY,
                         cmds, 24, &count) == 0);
    assert(count == 24);
    for (unsigned i = 0; i < 24; ++i)
        assert(cmds[i].address == 0x100 + i);
}

static void test_all_request_slots_and_generation_wrap(void)
{
    YudiVmModel *m = calloc(1, sizeof(*m));
    assert(m != NULL);
    assert(yudi_vm_init(m) == 0);
    for (unsigned node = 0; node < YUDI_VM_MAX_NODES; ++node)
        assert(yudi_vm_add_node(m, node + 1, 1, 8, 0, 0) == 0);
    for (unsigned client = 0; client < YUDI_VM_MAX_CLIENTS; ++client) {
        for (unsigned node = 0; node < YUDI_VM_MAX_NODES; ++node) {
            assert(yudi_vm_request(m, client, node + 1, 1,
                                   YUDI_VM_TAG_AMC, 1, 1) == 0);
        }
    }
    assert(m->num_nodes == 160);
    unsigned occupied = 0;
    for (unsigned i = 0; i < YUDI_VM_MAX_REQUESTS; ++i)
        occupied += m->requests[i].occupied != 0;
    assert(occupied == YUDI_VM_MAX_REQUESTS);
    assert(yudi_vm_request(m, 0, 1, 2, YUDI_VM_TAG_AMC, 2, 2) == 0);

    /* Generation is a monotone 32-bit lease; zero after wrap is not newer. */
    assert(yudi_vm_request(m, 0, 1, UINT32_MAX,
                           YUDI_VM_TAG_AMC, 3, 3) == 0);
    assert(yudi_vm_request(m, 0, 1, 0,
                           YUDI_VM_TAG_AMC, 4, 4) == YUDI_VM_ERR_STALE);
    free(m);
}

static void test_input_limits(void)
{
    YudiVmModel m;
    uint32_t nodes[1] = {1};
    assert(yudi_vm_init(NULL) == -1);
    assert(yudi_vm_recompute(NULL, 0) == YUDI_VM_ERR_INPUT);
    assert(yudi_vm_init(&m) == 0);
    assert(yudi_vm_add_node(&m, 1, 0, 8, 0, 0) == YUDI_VM_ERR_INPUT);
    assert(yudi_vm_add_node(&m, 1, 1, 0, 0, 0) == YUDI_VM_ERR_INPUT);
    assert(yudi_vm_add_node(&m, 1, 1, 8, 0, 0) == 0);
    assert(yudi_vm_add_bcm(&m, "BAD", 0x10, 0, 1, 0,
                           0, 0, 0, 0, nodes, 1) == YUDI_VM_ERR_INPUT);
    assert(yudi_vm_add_bcm(&m, "BAD", 0x10, 1, 1, 0,
                           0, 0, 0, 0, NULL, 1) == YUDI_VM_ERR_INPUT);
    assert(yudi_vm_request(&m, YUDI_VM_MAX_CLIENTS, 1, 1, 0, 0, 0) ==
           YUDI_VM_ERR_INPUT);
    assert(yudi_vm_request(&m, 0, 999, 1, 0, 0, 0) == YUDI_VM_ERR_INPUT);
    assert(yudi_vm_batch(&m, 3, 0, NULL, 0, NULL) == YUDI_VM_ERR_INPUT);
}

int main(void)
{
    test_ab_sum_ib_max_and_generation();
    test_generation_epoch_is_client_wide_across_nodes();
    test_per_bcm_vote_scale();
    test_tags_default_always_and_perf();
    test_floor_applies_to_every_bucket();
    test_bcm_takes_max_across_nodes_not_sum();
    test_acv_width_zero_enable_and_perf_masks();
    test_keepalive_early_and_late_rules();
    test_overflow_retains_previous_generation();
    test_vcd_batch_commit_wait_validity_and_clamp();
    test_large_vote_clamps_before_narrowing();
    test_failed_recompute_keeps_all_bcms_old();
    test_geometry_wraparound_and_model_instances_are_independent();
    test_batch_only_contains_touched_path_nodes();
    test_real_gpu_path_vectors_are_contributions_only();
    test_full_waipio_capacity_and_55_node_fanout();
    test_batch_can_export_all_24_for_txn_segmentation();
    test_all_request_slots_and_generation_wrap();
    test_input_limits();
    puts("yudi-voter-model: PASS");
    return 0;
}
