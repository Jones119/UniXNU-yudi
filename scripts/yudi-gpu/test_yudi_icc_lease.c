/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fail-closed tests for the additive software-generation/lease evidence model. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_icc_lease.h"

static const char session_text[] = "4A3B5837-EBE0-48B7-954B-804874E25A01";
static const char other_session[] = "123e4567-e89b-12d3-a456-426614174000";

static YudiIccLeaseCommand keyboard_commands[6] = {
    {0, 0, 0x10108, 0x42e00, 1800},
    {0, 0, 0x10108, 0x42e08, 4},
    {0, 0, 0x10108, 0x42e04, 1},
    {0, 0, 0x10108, 0x41500, 2700},
    {0, 0, 0x10108, 0x41508, 4},
    {0, 0, 0x10108, 0x41504, 1},
};

static void fill_hash(uint8_t hash[YUDI_IL_HASH_BYTES], uint8_t value)
{
    memset(hash, value, YUDI_IL_HASH_BYTES);
}

static void setup_model(YudiIccLeaseModel *model)
{
    YudiIccLeasePlan plan;
    memset(&plan, 0, sizeof(plan));
    plan.domain = 0;
    plan.drv = 0;
    plan.tcs = 0;
    plan.topology_revision = 40;
    plan.cmd_db_revision = 7;
    fill_hash(plan.topology_hash, 0x11);
    fill_hash(plan.cmd_db_hash, 0x22);
    fill_hash(plan.plan_hash, 0x33);
    memcpy(plan.commands, keyboard_commands, sizeof(keyboard_commands));
    plan.command_count = 6;
    yudi_il_model_init(model);
    assert(yudi_il_set_plan(model, &plan) == YUDI_IL_OK);
}

static YudiIccLeaseInput valid_input(void)
{
    YudiIccLeaseInput in;
    memset(&in, 0, sizeof(in));
    assert(yudi_il_parse_session(session_text, in.boot_session) == 0);
    memcpy(in.lease.boot_session, in.boot_session, YUDI_IL_SESSION_BYTES);
    in.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    in.lease.purpose = in.purpose;
    in.read_sequence = 100;
    in.software_ledger_generation = 9;
    in.observed_software_generation = 9;
    in.current_software_generation = 9;
    in.software_generation_after = 9;
    in.topology_revision = 40;
    in.cmd_db_revision = 7;
    fill_hash(in.topology_hash, 0x11);
    fill_hash(in.cmd_db_hash, 0x22);

    /* Hardware generation stays explicitly unknown, not zero-as-observed. */
    in.hardware_rsc_generation = 0;
    in.rsc_generation_valid = 0;

    in.lease.lease_id = 501;
    in.lease.state = YUDI_IL_LEASE_HELD;
    in.lease.scope = YUDI_IL_SCOPE_KNOWN_WRITERS;
    in.lease.domain = 0;
    in.lease.drv = 0;
    in.lease.tcs = 0;
    in.lease.owner_id = 1;
    in.lease.software_generation = 9;
    fill_hash(in.lease.plan_hash, 0x33);
    fill_hash(in.lease.transaction_hash, 0x44);
    in.lease.expires_at = 1000;
    in.now_monotonic = 500;
    in.conflicting_leases = 0;

    in.writers[0].writer_id = 1;
    in.writers[0].domain = 0;
    in.writers[0].drv = 0;
    in.writers[0].tcs = 0;
    in.writers[0].uses_same_lock_entry = 1;
    in.writers[1].writer_id = 2;
    in.writers[1].domain = 0;
    in.writers[1].drv = 0;
    in.writers[1].tcs = 0;
    in.writers[1].uses_same_lock_entry = 1;
    in.writer_count = 2;
    in.shared_lock_state = YUDI_IL_LOCK_OBSERVED;
    in.shared_lock_evidence = YUDI_IL_LOCK_EVIDENCE_RUNTIME_REGISTRY;
    in.unknown_writers = YUDI_IL_UNKNOWN_NO_OTHER_WRITERS;
    in.same_drv_unregistered_writers = 0;

    memcpy(in.commands, keyboard_commands, sizeof(keyboard_commands));
    in.command_count = 6;
    fill_hash(in.transaction_hash, 0x44);
    in.submitted = 1;
    in.completed = 1;
    in.cleanup_complete = 1;
    /* Synthetic claimed completion only; eligibility remains disabled because
     * this module has no authenticated transport backend. */
    in.transport_backend = YUDI_IL_TRANSPORT_REAL_RPMH;
    return in;
}

static int evaluate(YudiIccLeaseModel *model, YudiIccLeaseInput *in,
                    YudiIccLeaseResult *out)
{
    memset(out, 0xa5, sizeof(*out));
    return yudi_il_evaluate(model, in, out);
}

static void assert_all_ineligible(const YudiIccLeaseResult *out)
{
    assert(out->scoped_transfer_eligible == 0);
    assert(out->global_commit_eligible == 0);
    assert(out->stage31_release_eligible == 0);
}

static void test_valid_scope_conditions_never_release_global_or_stage31(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;

    setup_model(&model);
    assert(evaluate(&model, &in, &out) == YUDI_IL_OK);
    assert(out.purpose == YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE);
    assert(out.scoped_preconditions_met == 0);
    assert(out.block_reasons & YUDI_IL_BLOCK_TRANSPORT_UNAVAILABLE);
    assert(out.registered_writers_lock_bound == 1);
    assert(out.shared_lock_observed == YUDI_IL_LOCK_OBSERVED);
    assert(out.hardware_rsc_generation == 0);
    assert(out.rsc_generation_valid == 0);
    assert(out.software_ledger_generation == 9);
    assert(out.global_owner == 0 && out.cross_voter_order == 0);
    assert(out.all_writers_current == 0 && out.freshness == 0);
    assert_all_ineligible(&out);
    assert(out.block_reasons == YUDI_IL_BLOCK_TRANSPORT_UNAVAILABLE);

    in.transport_backend = YUDI_IL_TRANSPORT_NONE;
    setup_model(&model);
    assert(evaluate(&model, &in, &out) == YUDI_IL_OK);
    assert(out.scoped_preconditions_met == 0);
    assert(out.block_reasons & YUDI_IL_BLOCK_TRANSPORT_UNAVAILABLE);
    assert_all_ineligible(&out);
}

static void test_software_generation_cannot_fill_hardware_field(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;

    setup_model(&model);
    in.hardware_rsc_generation = in.current_software_generation;
    in.rsc_generation_valid = 1;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_HARDWARE_GENERATION);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);

    in = valid_input();
    setup_model(&model);
    in.hardware_rsc_generation = 9;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_HARDWARE_GENERATION);
}

static void test_missing_fake_conflicting_expired_lost_and_mismatched_lease(void)
{
    struct Case {
        const char *name;
        int kind;
        int expected;
    } cases[] = {
        {"not-held", 1, YUDI_IL_ERR_LEASE},
        {"requested", 2, YUDI_IL_ERR_LEASE},
        {"expired-state", 3, YUDI_IL_ERR_LEASE},
        {"lost", 4, YUDI_IL_ERR_LEASE},
        {"conflict", 5, YUDI_IL_ERR_LEASE_CONFLICT},
        {"expired-clock", 6, YUDI_IL_ERR_LEASE},
        {"wrong-tcs", 7, YUDI_IL_ERR_LEASE},
        {"wrong-drv", 8, YUDI_IL_ERR_LEASE},
        {"wrong-session", 9, YUDI_IL_ERR_SESSION},
        {"wrong-generation", 10, YUDI_IL_ERR_GENERATION},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        YudiIccLeaseModel model;
        YudiIccLeaseInput in = valid_input();
        YudiIccLeaseResult out;
        setup_model(&model);
        switch (cases[i].kind) {
        case 1: in.lease.state = YUDI_IL_LEASE_NOT_HELD; break;
        case 2: in.lease.state = YUDI_IL_LEASE_REQUESTED; break;
        case 3: in.lease.state = YUDI_IL_LEASE_EXPIRED; break;
        case 4: in.lease.state = YUDI_IL_LEASE_LOST; break;
        case 5: in.conflicting_leases = 1; break;
        case 6: in.now_monotonic = in.lease.expires_at; break;
        case 7: in.lease.tcs = 1; break;
        case 8: in.lease.drv = 1; break;
        case 9: assert(yudi_il_parse_session(other_session,
                                              in.lease.boot_session) == 0); break;
        case 10: in.lease.software_generation = 8; break;
        }
        assert(evaluate(&model, &in, &out) == cases[i].expected);
        assert(out.scoped_preconditions_met == 0);
        assert_all_ineligible(&out);
    }
}

static void test_documentation_and_decoder_flags_are_not_shared_lock(void)
{
    for (unsigned evidence = YUDI_IL_LOCK_EVIDENCE_NONE;
         evidence <= YUDI_IL_LOCK_EVIDENCE_DECODER_FIELD; ++evidence) {
        YudiIccLeaseModel model;
        YudiIccLeaseInput in = valid_input();
        YudiIccLeaseResult out;
        setup_model(&model);
        in.shared_lock_evidence = evidence;
        assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_LOCK);
        assert(out.registered_writers_lock_bound == 0);
        assert(out.scoped_preconditions_met == 0);
        assert_all_ineligible(&out);
    }
}

static void test_keyboard_success_without_same_lock_entry_is_not_enough(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;

    setup_model(&model);
    /* Keyboard six-op completion is represented by command/transport evidence,
     * but its real MMIO path did not enter this shared lease entry. */
    in.writers[0].uses_same_lock_entry = 0;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_LOCK);
    assert(out.registered_writers_lock_bound == 0);
    assert(out.scoped_preconditions_met == 0);
}

static void test_global_scope_label_cannot_replace_global_evidence(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;
    setup_model(&model);
    in.lease.scope = YUDI_IL_SCOPE_GLOBAL_ALL_SYSTEM;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_LEASE);
    assert_all_ineligible(&out);
}

static void test_unknown_writers_are_not_confirmed_absent(void)
{
    unsigned states[] = {YUDI_IL_UNKNOWN_UNKNOWN,
                         YUDI_IL_UNKNOWN_PRESENT};
    for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
        YudiIccLeaseModel model;
        YudiIccLeaseInput in = valid_input();
        YudiIccLeaseResult out;
        setup_model(&model);
        in.unknown_writers = states[i];
        assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_UNKNOWN_WRITER);
        assert(in.unknown_writers == states[i]);
        assert(out.unknown_writers == 0); /* error result is cleared */
        assert(out.scoped_preconditions_met == 0);
        assert_all_ineligible(&out);
    }
}

static void test_same_drv_unregistered_gpu_writer_still_blocks_scope(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;
    setup_model(&model);
    /* GPU power now uses the shared entry; GPU clock remains the one known
     * same-DRV writer outside it.  Any nonzero count blocks scope. */
    in.same_drv_unregistered_writers = 1;
    assert(evaluate(&model, &in, &out) ==
           YUDI_IL_ERR_SAME_DRV_UNREGISTERED);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);
    in.same_drv_unregistered_writers = 2;
    assert(evaluate(&model, &in, &out) ==
           YUDI_IL_ERR_SAME_DRV_UNREGISTERED);
    assert_all_ineligible(&out);
}

static void test_replay_sequence_generation_session_and_topology(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;

    setup_model(&model);
    assert(evaluate(&model, &in, &out) == YUDI_IL_OK);

    in.read_sequence = 100;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_STALE_SEQUENCE);
    in.read_sequence = 99;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_STALE_SEQUENCE);

    in.read_sequence = 101;
    in.software_ledger_generation = 8;
    in.observed_software_generation = 8;
    in.current_software_generation = 8;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_GENERATION);

    in = valid_input();
    in.read_sequence = 101;
    in.topology_revision = 39;
    setup_model(&model);
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_TOPOLOGY);

    in = valid_input();
    in.read_sequence = 101;
    setup_model(&model);
    assert(yudi_il_parse_session(other_session, in.boot_session) == 0);
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_SESSION);
}

static void test_command_plan_transport_and_generation_after_match(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;

    setup_model(&model);
    in.commands[2].data = 0;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_COMMAND_MISMATCH);

    in = valid_input();
    setup_model(&model);
    in.transaction_hash[0] ^= 1;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_TRANSACTION);

    in = valid_input();
    setup_model(&model);
    in.cleanup_complete = 0;
    assert(evaluate(&model, &in, &out) == YUDI_IL_OK);
    assert(out.scoped_preconditions_met == 0);
    assert(out.block_reasons & YUDI_IL_BLOCK_TRANSPORT_INCOMPLETE);
    assert_all_ineligible(&out);

    in = valid_input();
    setup_model(&model);
    in.software_generation_after = 10;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_GENERATION);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);
}

/* Reproduce S4's hand-mapped boot-local snapshot.  All ledger/plan/writer
 * conditions are made valid, but purpose and boot-local evidence values must
 * still be rejected before scoped preconditions can become true. */
static void test_boot_local_snapshot_cannot_become_icc_evidence(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in = valid_input();
    YudiIccLeaseResult out;
    setup_model(&model);

    in.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
    in.lease.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
    in.lease.software_generation = 1;
    in.software_ledger_generation = in.observed_software_generation =
        in.current_software_generation = in.software_generation_after = 1;
    in.now_monotonic = 0;
    in.lease.expires_at = UINT64_MAX;
    memset(in.lease.transaction_hash, 0, sizeof(in.lease.transaction_hash));
    memset(in.transaction_hash, 0, sizeof(in.transaction_hash));
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_PURPOSE);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);

    in = valid_input();
    in.purpose = YUDI_IL_PURPOSE_NONE;
    in.lease.purpose = YUDI_IL_PURPOSE_NONE;
    setup_model(&model);
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_PURPOSE);

    in = valid_input();
    in.lease.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
    setup_model(&model);
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_PURPOSE);
}

static void test_zero_plan_topology_and_cmd_db_hashes_are_rejected(void)
{
    YudiIccLeasePlan plan;
    unsigned char *hashes[] = {
        plan.plan_hash, plan.topology_hash, plan.cmd_db_hash
    };
    memset(&plan, 0, sizeof(plan));
    plan.topology_revision = 40;
    plan.cmd_db_revision = 7;
    fill_hash(plan.topology_hash, 0x11);
    fill_hash(plan.cmd_db_hash, 0x22);
    fill_hash(plan.plan_hash, 0x33);
    memcpy(plan.commands, keyboard_commands, sizeof(keyboard_commands));
    plan.command_count = 6;
    for (unsigned i = 0; i < sizeof(hashes) / sizeof(hashes[0]); ++i) {
        YudiIccLeaseModel model;
        yudi_il_model_init(&model);
        memset(hashes[i], 0, YUDI_IL_HASH_BYTES);
        assert(yudi_il_set_plan(&model, &plan) == YUDI_IL_ERR_INPUT);
        assert(!model.initialized);
        fill_hash(hashes[i], (uint8_t)(0x11 * (i + 1)));
    }
}

static void test_icc_purpose_requires_fresh_finite_bound_evidence(void)
{
    struct Case { const char *name; int kind; int expected; } cases[] = {
        {"zero-transaction-hash", 0, YUDI_IL_ERR_TRANSACTION},
        {"infinite-expiry", 1, YUDI_IL_ERR_LEASE},
        {"expired", 2, YUDI_IL_ERR_LEASE},
        {"old-generation", 3, YUDI_IL_ERR_GENERATION},
        {"generation-after", 4, YUDI_IL_ERR_GENERATION},
        {"zero-session", 5, YUDI_IL_ERR_SESSION},
        {"zero-read-sequence", 6, YUDI_IL_ERR_STALE_SEQUENCE},
        {"nonmonotonic-now", 7, YUDI_IL_ERR_LEASE},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        YudiIccLeaseModel model;
        YudiIccLeaseInput in = valid_input();
        YudiIccLeaseResult out;
        setup_model(&model);
        switch (cases[i].kind) {
        case 0:
            memset(in.lease.transaction_hash, 0, 32);
            memset(in.transaction_hash, 0, 32);
            break;
        case 1: in.lease.expires_at = UINT64_MAX; break;
        case 2: in.now_monotonic = in.lease.expires_at; break;
        case 3: in.lease.software_generation = 8; break;
        case 4: in.software_generation_after = 10; break;
        case 5: memset(in.boot_session, 0, 16); break;
        case 6: in.read_sequence = 0; break;
        case 7:
            assert(evaluate(&model, &in, &out) == YUDI_IL_OK);
            in.read_sequence = 101;
            in.now_monotonic = 500;
            break;
        }
        assert(evaluate(&model, &in, &out) == cases[i].expected);
        assert(out.purpose == 0);
        assert(out.scoped_preconditions_met == 0);
        assert_all_ineligible(&out);
    }
}

static void test_icc_runtime_purpose_is_unsupported_without_transport(void)
{
    YudiIccRuntime rt = {0};
    YudiIccRuntimeOps ops = {};
    YudiIccLeaseAcquire a = {0};
    /* Zero ops are rejected before any lock use; purpose validation is first
     * in init, so an invalid purpose must not be silently converted. */
    assert(yudi_il_runtime_init(&rt, YUDI_IL_PURPOSE_NONE, 0, 0, &ops) ==
           YUDI_IL_ERR_PURPOSE);
    assert(yudi_il_runtime_init(&rt, 99, 0, 0, &ops) ==
           YUDI_IL_ERR_PURPOSE);
    a.purpose = YUDI_IL_PURPOSE_NONE;
    assert(yudi_il_runtime_acquire(&rt, &a) ==
           YUDI_IL_ERR_RUNTIME_UNINITIALIZED);
}

/* Step 4: writer drv/TCS/domain must match the bound plan; unknown_writers=0
 * is UNKNOWN and must never be interpreted as NO_OTHER_WRITERS. */
static void test_step4_writer_drv_tcs_mismatch_and_unknown_writers(void)
{
    YudiIccLeaseModel model;
    YudiIccLeaseInput in;
    YudiIccLeaseResult out;

    setup_model(&model);
    in = valid_input();
    in.writers[0].drv = 1;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_LOCK);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);

    setup_model(&model);
    in = valid_input();
    in.writers[1].tcs = 1;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_LOCK);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);

    setup_model(&model);
    in = valid_input();
    in.writers[0].domain = 1;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_LOCK);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);

    assert(YUDI_IL_UNKNOWN_UNKNOWN == 0);
    assert(YUDI_IL_UNKNOWN_NO_OTHER_WRITERS == 1);
    setup_model(&model);
    in = valid_input();
    in.unknown_writers = YUDI_IL_UNKNOWN_UNKNOWN;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_UNKNOWN_WRITER);
    assert(out.unknown_writers == YUDI_IL_UNKNOWN_UNKNOWN);
    assert(out.unknown_writers != YUDI_IL_UNKNOWN_NO_OTHER_WRITERS);
    assert(out.scoped_preconditions_met == 0);
    assert_all_ineligible(&out);

    setup_model(&model);
    in = valid_input();
    in.same_drv_unregistered_writers = 0;
    in.unknown_writers = YUDI_IL_UNKNOWN_UNKNOWN;
    assert(evaluate(&model, &in, &out) == YUDI_IL_ERR_UNKNOWN_WRITER);
    assert_all_ineligible(&out);
}

int main(void)
{
    test_valid_scope_conditions_never_release_global_or_stage31();
    test_software_generation_cannot_fill_hardware_field();
    test_missing_fake_conflicting_expired_lost_and_mismatched_lease();
    test_documentation_and_decoder_flags_are_not_shared_lock();
    test_keyboard_success_without_same_lock_entry_is_not_enough();
    test_global_scope_label_cannot_replace_global_evidence();
    test_unknown_writers_are_not_confirmed_absent();
    test_same_drv_unregistered_gpu_writer_still_blocks_scope();
    test_replay_sequence_generation_session_and_topology();
    test_command_plan_transport_and_generation_after_match();
    test_boot_local_snapshot_cannot_become_icc_evidence();
    test_zero_plan_topology_and_cmd_db_hashes_are_rejected();
    test_icc_purpose_requires_fresh_finite_bound_evidence();
    test_icc_runtime_purpose_is_unsupported_without_transport();
    test_step4_writer_drv_tcs_mismatch_and_unknown_writers();
    puts("PASS: test_yudi_icc_lease");
    return 0;
}
