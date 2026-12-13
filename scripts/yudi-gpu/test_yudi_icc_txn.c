/* Host tests for offline ICC payload grouping and failure retention. */
#include "yudi_icc_txn.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static YudiIccTxnEvidence valid_evidence(void)
{
    YudiIccTxnEvidence e;
    memset(&e, 0, sizeof(e));
    e.voter_index = 0;
    e.ledger_generation = 41;
    e.observed_generation = 41;
    e.topology_complete = 1;
    e.all_clients_current = 1;
    e.ledger_recomputed = 1;
    e.ownership_current = 1;
    e.unified_lock_held = 1;
    e.cross_voter_order_valid = 1;
    e.tcs_wait = 1;
    return e;
}

static YudiIccTxnPlan two_segment_plan(void);

static void make_cmd(YudiVmCmd *c, uint32_t address, uint8_t vcd)
{
    memset(c, 0, sizeof(*c));
    c->address = address;
    c->vcd = vcd;
    c->x = 10;
    c->y = 20;
    c->valid = 1;
    c->voter_index = 0;
    c->data = (1u << 29) | (10u << 14) | 20u;
}

static void test_group_does_not_split_across_payloads(void)
{
    YudiVmCmd cmds[17];
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();
    unsigned i;

    for (i = 0; i < 9; ++i) make_cmd(&cmds[i], 0x100 + i, 2);
    for (i = 9; i < 17; ++i) make_cmd(&cmds[i], 0x200 + i, 5);

    assert(yudi_icc_txn_plan(cmds, 17, &e, &plan) == 0);
    assert(plan.command_count == 17);
    assert(plan.segment_count == 2);
    assert(plan.requires_multiple_payloads == 1);
    assert(plan.segments[0].first_command == 0);
    assert(plan.segments[0].command_count == 9);
    assert(plan.segments[0].first_vcd == 2);
    assert(plan.segments[0].last_vcd == 2);
    assert(plan.segments[0].commit_mask == (1u << 8));
    assert(plan.segments[0].wait_mask == (1u << 8));
    assert(plan.segments[1].first_command == 9);
    assert(plan.segments[1].command_count == 8);
    assert(plan.segments[1].first_vcd == 5);
    assert(plan.segments[1].last_vcd == 5);
    assert(plan.segments[1].commit_mask == (1u << 7));
    assert(plan.segments[1].wait_mask == (1u << 7));

    e.tcs_wait = 0;
    assert(yudi_icc_txn_plan(cmds, 17, &e, &plan) == 0);
    assert(plan.segments[0].commit_mask == (1u << 8));
    assert(plan.segments[0].wait_mask == 0);
}

static void test_multiple_vcd_commits_share_one_payload(void)
{
    YudiVmCmd cmds[4];
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();

    make_cmd(&cmds[0], 0x100, 1);
    make_cmd(&cmds[1], 0x101, 1);
    make_cmd(&cmds[2], 0x200, 3);
    make_cmd(&cmds[3], 0x300, 7);

    assert(yudi_icc_txn_plan(cmds, 4, &e, &plan) == 0);
    assert(plan.segment_count == 1);
    assert(plan.segments[0].command_count == 4);
    assert(plan.segments[0].commit_mask == ((1u << 1) | (1u << 2) | (1u << 3)));
    assert(plan.segments[0].wait_mask == plan.segments[0].commit_mask);
}

static void test_incomplete_or_inconsistent_evidence_is_refused(void)
{
    YudiVmCmd cmd;
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();

    make_cmd(&cmd, 0x100, 0);
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == 0);

    e.topology_complete = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.all_clients_current = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.ledger_recomputed = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.ownership_current = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.observed_generation = 40;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.ledger_generation = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.voter_index = 2;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    cmd.voter_index = 1;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_VOTER);
    cmd.voter_index = 0;

    assert(yudi_icc_txn_plan(NULL, 1, &e, &plan) == YUDI_ICC_TXN_INPUT);
    assert(yudi_icc_txn_plan(&cmd, 0, &e, &plan) == YUDI_ICC_TXN_INPUT);
    assert(yudi_icc_txn_plan(&cmd, 1, NULL, &plan) == YUDI_ICC_TXN_INPUT);
    assert(yudi_icc_txn_plan(&cmd, 1, &e, NULL) == YUDI_ICC_TXN_INPUT);
}

static void test_invalid_command_layout_is_refused(void)
{
    YudiVmCmd cmds[17];
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();
    unsigned i;

    for (i = 0; i < 17; ++i) make_cmd(&cmds[i], 0x100 + i, 1);
    assert(yudi_icc_txn_plan(cmds, 17, &e, &plan) ==
           YUDI_ICC_TXN_GROUP_TOO_LARGE);

    make_cmd(&cmds[0], 0x100, 4);
    make_cmd(&cmds[1], 0x101, 3);
    assert(yudi_icc_txn_plan(cmds, 2, &e, &plan) == YUDI_ICC_TXN_ORDER);

    make_cmd(&cmds[0], 0, 1);
    make_cmd(&cmds[1], 0x101, 1);
    assert(yudi_icc_txn_plan(cmds, 2, &e, &plan) == YUDI_ICC_TXN_INPUT);

    make_cmd(&cmds[0], 0x100, 1);
    cmds[0].data ^= 1u << 14;
    assert(yudi_icc_txn_plan(cmds, 1, &e, &plan) == YUDI_ICC_TXN_DATA);

    make_cmd(&cmds[0], 0x100, 1);
    cmds[0].valid = 0;
    assert(yudi_icc_txn_plan(cmds, 1, &e, &plan) == YUDI_ICC_TXN_DATA);
}

static void test_lock_and_cross_voter_order_are_required(void)
{
    YudiVmCmd cmd;
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();

    make_cmd(&cmd, 0x100, 0);
    e.unified_lock_held = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.cross_voter_order_valid = 0;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == YUDI_ICC_TXN_EVIDENCE);
    /* Display has an independent voter, but the same global ordering gate. */
    e = valid_evidence();
    e.voter_index = 1;
    cmd.voter_index = 1;
    assert(yudi_icc_txn_plan(&cmd, 1, &e, &plan) == 0);
}

static void test_generation_change_during_execution_retains(void)
{
    YudiIccTxnPlan plan = two_segment_plan();
    YudiIccTxnExec exec;
    unsigned segment = 0;

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(yudi_icc_txn_exec_generation(&exec, 42) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
    assert(yudi_icc_txn_exec_done(&exec, 0, 41, 0, 1, 0) == YUDI_ICC_TXN_STATE);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == YUDI_ICC_TXN_STATE);

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(yudi_icc_txn_exec_done(&exec, 0, 41, -110, 0, -6) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
    assert(exec.last_transport_rc == -110 && exec.last_cleanup_rc == -6);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == YUDI_ICC_TXN_STATE);

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(yudi_icc_txn_exec_done(&exec, 0, 41, 0, 1, 0) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_READY);
    assert(yudi_icc_txn_exec_generation(&exec, 42) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == YUDI_ICC_TXN_STATE);
}

static void test_next_and_done_recheck_generation_without_separate_call(void)
{
    YudiIccTxnPlan plan = two_segment_plan();
    YudiIccTxnExec exec;
    unsigned segment = 0;

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 42, 1, &segment) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
    assert(yudi_icc_txn_exec_done(&exec, 0, 42, 0, 1, 0) ==
           YUDI_ICC_TXN_STATE);

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(yudi_icc_txn_exec_done(&exec, 0, 42, 0, 1, 0) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
    assert(exec.last_transport_rc == 0 && exec.last_cleanup_rc == 0);
    assert(exec.completion_seen == 1);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) ==
           YUDI_ICC_TXN_STATE);

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(yudi_icc_txn_exec_done(&exec, 0, 41, 0, 1, 0) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_READY);
    assert(yudi_icc_txn_exec_next(&exec, 42, 1, &segment) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
}

static void test_no_change_rejects_unbounded_baseline_count(void)
{
    YudiVmCmd current, baseline;
    YudiIccTxnEvidence e = valid_evidence();
    unsigned decision = 99;

    make_cmd(&current, 0x100, 1);
    baseline = current;
    e.baseline_confirmed = 1;
    e.baseline_generation = 41;
    e.rsc_freshness_confirmed = 1;
    assert(yudi_icc_txn_no_change(&current, 1, &baseline,
                                  YUDI_ICC_TXN_MAX_COMMANDS + 1,
                                  &e, &decision) == YUDI_ICC_TXN_INPUT);
    assert(decision == 99);
    assert(yudi_icc_txn_no_change(&current, 1, NULL, 1, &e, &decision) ==
           YUDI_ICC_TXN_INPUT);
}

static void test_no_change_requires_exact_confirmed_baseline(void)
{
    YudiVmCmd current[2], baseline[2];
    YudiIccTxnEvidence e = valid_evidence();
    unsigned decision = 99;

    make_cmd(&current[0], 0x100, 1);
    make_cmd(&current[1], 0x101, 1);
    memcpy(baseline, current, sizeof(current));
    e.baseline_confirmed = 1;
    e.baseline_generation = 41;
    e.rsc_freshness_confirmed = 1;
    int nochange_rc = yudi_icc_txn_no_change(current, 2, baseline, 2, &e, &decision);
    if (nochange_rc != 0) fprintf(stderr, "nochange rc=%d\n", nochange_rc);
    assert(nochange_rc == 0);
    assert(decision == 1);

    baseline[1].y += 1;
    baseline[1].data = (baseline[1].data & ~YUDI_VM_VOTE_MASK) | baseline[1].y;
    assert(yudi_icc_txn_no_change(current, 2, baseline, 2, &e, &decision) == 0);
    assert(decision == 0);
    memcpy(baseline, current, sizeof(current));
    e.baseline_confirmed = 0;
    assert(yudi_icc_txn_no_change(current, 2, baseline, 2, &e, &decision) ==
           YUDI_ICC_TXN_EVIDENCE);
    e.baseline_confirmed = 1;
    e.observed_generation = 40;
    assert(yudi_icc_txn_no_change(current, 2, baseline, 2, &e, &decision) ==
           YUDI_ICC_TXN_EVIDENCE);
    e = valid_evidence();
    e.baseline_confirmed = 1;
    e.baseline_generation = 41;
    e.rsc_freshness_confirmed = 1;
    current[0].data ^= 1u << 14;
    memcpy(baseline, current, sizeof(current));
    assert(yudi_icc_txn_no_change(current, 2, baseline, 2, &e, &decision) ==
           YUDI_ICC_TXN_DATA);
    current[0].data ^= 1u << 14;
    memcpy(baseline, current, sizeof(current));
    /* Exact command equality still does not prove RSC freshness. */
    e = valid_evidence();
    e.baseline_confirmed = 1;
    e.baseline_generation = 41;
    e.rsc_freshness_confirmed = 0;
    assert(yudi_icc_txn_no_change(current, 2, baseline, 2, &e, &decision) == 0);
    assert(decision == 0);
}

static void test_segment_capacity_checks_before_write(void)
{
    YudiVmCmd cmds[64];
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();
    unsigned i;

    /* Nine-command VCD groups cannot share a 16-command payload. Six groups
     * force the fifth closed payload before the final-capacity check. */
    for (i = 0; i < 54; ++i) make_cmd(&cmds[i], 0x100 + i, i / 9 + 1);
    assert(yudi_icc_txn_plan(cmds, 54, &e, &plan) == YUDI_ICC_TXN_CAPACITY);

    /* Four segments remain valid at the exact capacity boundary. */
    assert(yudi_icc_txn_plan(cmds, 36, &e, &plan) == 0);
    assert(plan.segment_count == 4);
}

static YudiIccTxnPlan two_segment_plan(void)
{
    YudiVmCmd cmds[17];
    YudiIccTxnPlan plan;
    YudiIccTxnEvidence e = valid_evidence();
    unsigned i;

    for (i = 0; i < 9; ++i) make_cmd(&cmds[i], 0x100 + i, 2);
    for (i = 9; i < 17; ++i) make_cmd(&cmds[i], 0x200 + i, 5);
    assert(yudi_icc_txn_plan(cmds, 17, &e, &plan) == 0);
    return plan;
}

static void test_execution_requires_ordered_completion(void)
{
    YudiIccTxnPlan plan = two_segment_plan();
    YudiIccTxnExec exec;
    unsigned segment = 99;

    yudi_icc_txn_exec_init(&exec, &plan);
    assert(exec.state == YUDI_ICC_TXN_EXEC_READY);
    assert(yudi_icc_txn_exec_next(&exec, 41, 0, &segment) == YUDI_ICC_TXN_STATE);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(segment == 0 && exec.state == YUDI_ICC_TXN_EXEC_BUSY);
    assert(yudi_icc_txn_exec_next(&exec, 41, 0, &segment) == YUDI_ICC_TXN_STATE);
    assert(yudi_icc_txn_exec_done(&exec, 0, 41, 0, 1, 0) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_READY);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
    assert(yudi_icc_txn_exec_done(&exec, 1, 41, 0, 1, 0) == 0);
    assert(exec.state == YUDI_ICC_TXN_EXEC_COMPLETE);
    assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == YUDI_ICC_TXN_STATE);
}

static void test_failure_or_unknown_completion_retains(void)
{
    unsigned test;

    for (test = 0; test < 4; ++test) {
        YudiIccTxnPlan plan = two_segment_plan();
        YudiIccTxnExec exec;
        unsigned segment = 0;
        int rc = test == 0 ? -5 : 0;
        int cleanup = test == 2 ? -6 : 0;
        int complete = test == 1 ? 0 : (test == 3 ? 2 : 1);

        yudi_icc_txn_exec_init(&exec, &plan);
        assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) == 0);
        assert(yudi_icc_txn_exec_done(&exec, 0, 41, rc, complete, cleanup) == 0);
        assert(exec.state == YUDI_ICC_TXN_EXEC_RETAINED);
        assert(yudi_icc_txn_exec_next(&exec, 41, 1, &segment) ==
               YUDI_ICC_TXN_STATE);
        assert(yudi_icc_txn_exec_done(&exec, 1, 41, 0, 1, 0) ==
               YUDI_ICC_TXN_STATE);
    }
}

int main(void)
{
    test_group_does_not_split_across_payloads();
    test_multiple_vcd_commits_share_one_payload();
    test_incomplete_or_inconsistent_evidence_is_refused();
    test_invalid_command_layout_is_refused();
    test_segment_capacity_checks_before_write();
    test_execution_requires_ordered_completion();
    test_failure_or_unknown_completion_retains();
    test_lock_and_cross_voter_order_are_required();
    test_generation_change_during_execution_retains();
    test_next_and_done_recheck_generation_without_separate_call();
    test_no_change_rejects_unbounded_baseline_count();
    test_no_change_requires_exact_confirmed_baseline();
    puts("PASS: yudi ICC offline transaction grouping and retention");
    return 0;
}
