/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the offline known-writer/lock/floor evidence classifier.
 * No MMIO, RPMh, display access, CM3 release or transport is executed. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "yudi_icc_census.h"

static const uint8_t session[16] = {
    0x22, 0x74, 0x3c, 0x62, 0x49, 0x6d, 0x49, 0x57,
    0x84, 0xf7, 0x9f, 0x51, 0xa1, 0xd5, 0xb2, 0x00
};
static const uint8_t other_session[16] = {
    0x0f, 0x8e, 0x6a, 0x44, 0x7d, 0x21, 0x4f, 0x91,
    0xa5, 0x63, 0x2c, 0x8b, 0x7d, 0x9e, 0x10, 0x01
};

static YudiIccCensusWriter writer(unsigned id, unsigned domain, unsigned voter,
                                  unsigned kind)
{
    YudiIccCensusWriter w;
    memset(&w, 0, sizeof(w));
    w.id = id;
    w.domain = domain;
    w.voter_index = voter;
    w.kind = kind;
    w.static_known = 1;
    w.runtime_observed = YUDI_ICC_CENSUS_UNKNOWN;
    return w;
}

static YudiIccCensusPhase phase(uint8_t state)
{
    YudiIccCensusPhase p;
    memset(&p, 0, sizeof(p));
    p.state = state;
    return p;
}

static YudiIccCensusWrite write_record(uint32_t sequence)
{
    YudiIccCensusWrite w;
    memset(&w, 0, sizeof(w));
    w.identity.read_sequence = sequence;
    memcpy(w.identity.boot_session, session, 16);
    w.writer_id = YUDI_ICC_CENSUS_WRITER_KEYBOARD;
    w.domain = YUDI_ICC_CENSUS_RSC_APPS;
    w.voter_index = 0;
    w.tcs = 0;
    w.command_count = 1;
    w.ledger_generation = 7;
    w.observed_generation = 7;
    w.rsc_generation = 91;
    w.rsc_generation_valid = YUDI_ICC_CENSUS_OBSERVED;
    w.rsc_generation = 91;
    w.freshness = YUDI_ICC_CENSUS_FRESH_CURRENT;
    w.selection = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.msgid_write = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.addr_write = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.data_write = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.command_enable = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.wait_write = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.trigger = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.completion = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.cleanup = phase(YUDI_ICC_CENSUS_OBSERVED);
    w.cleaned_commands = 1;
    w.polls = 4;
    w.complete_commands = 1;
    w.expected_commands = 1;
    w.tcs_status = 1;
    w.transport_rc = 0;
    w.transport_calls = 1;
    return w;
}

static YudiIccCensusLock lock_record(uint32_t sequence)
{
    YudiIccCensusLock l;
    memset(&l, 0, sizeof(l));
    l.identity.read_sequence = sequence;
    memcpy(l.identity.boot_session, session, 16);
    l.domain = YUDI_ICC_CENSUS_RSC_APPS;
    l.voter_index = 0;
    l.ledger_generation = l.observed_generation = 7;
    l.ownership = YUDI_ICC_CENSUS_OBSERVED;
    l.generation = YUDI_ICC_CENSUS_OBSERVED;
    l.rsc_generation = 91;
    l.floor_ready = YUDI_ICC_CENSUS_UNKNOWN;
    l.unified_lock = YUDI_ICC_CENSUS_OBSERVED;
    l.cross_voter_order = YUDI_ICC_CENSUS_OBSERVED;
    l.all_writers_current = YUDI_ICC_CENSUS_OBSERVED;
    l.unknown_writers_absent = YUDI_ICC_CENSUS_UNKNOWN;
    return l;
}

static void init_registry(YudiIccCensusRegistry *r)
{
    assert(yudi_icc_census_registry_known_init(r) == 0);
}

static void init_ledger(YudiIccCensusLedger *ledger)
{
    memset(ledger, 0, sizeof(*ledger));
    memcpy(ledger->boot_session, session, 16);
    ledger->current_generation = 7;
}

static YudiIccCensusFloorSnapshot floor_snapshot(uint32_t sequence)
{
    YudiIccCensusFloorSnapshot f;
    memset(&f, 0, sizeof(f));
    f.identity.read_sequence = sequence;
    memcpy(f.identity.boot_session, session, 16);
    f.voter_index = 0;
    f.ledger_generation = f.observed_generation = 7;
    f.rsc_generation = 91;
    f.rsc_generation_valid = YUDI_ICC_CENSUS_OBSERVED;
    return f;
}

static YudiIccCensusFloor floor_node(unsigned node_id, unsigned provenance)
{
    YudiIccCensusFloor f;
    memset(&f, 0, sizeof(f));
    f.node_id = node_id;
    f.domain = YUDI_ICC_CENSUS_RSC_APPS;
    f.provenance = provenance;
    return f;
}

static YudiIccCensusLock eligible_lock(uint32_t sequence)
{
    YudiIccCensusLock l = lock_record(sequence);
    l.unknown_writers_absent = YUDI_ICC_CENSUS_OBSERVED;
    /* Deliberately only a claim; ledger floor state must be authoritative. */
    l.floor_ready = YUDI_ICC_CENSUS_OBSERVED;
    return l;
}

static void accept_runtime_floor(YudiIccCensusLedger *ledger, uint32_t sequence,
                                 YudiIccCensusSummary *summary)
{
    YudiIccCensusFloorSnapshot snapshot = floor_snapshot(sequence);
    YudiIccCensusFloor floor =
        floor_node(565, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
    floor.runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
    assert(yudi_icc_census_classify_floors(ledger, &snapshot, &floor, 1,
                                           summary) == 0);
    assert(summary->floor_source_ready == 1);
}

static void test_registry_is_not_a_complete_system_enumeration(void)
{
    YudiIccCensusRegistry r;
    YudiIccCensusWriter unknown;
    YudiIccCensusSummary summary;

    init_registry(&r);
    assert(r.count == 4);
    assert(r.all_system_writers_complete == YUDI_ICC_CENSUS_UNKNOWN);
    assert(r.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN);
    assert(yudi_icc_census_registry_summarize(&r, &summary) == 0);
    assert(summary.static_known_writers == 4);
    assert(summary.runtime_observed_writers == 0);
    assert(summary.all_system_writers_complete == 0);
    assert(summary.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN);
    r.unknown_writers = YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS;
    assert(yudi_icc_census_registry_summarize(&r, &summary) == 0);
    assert(summary.unknown_writers == YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS);
    r.unknown_writers = YUDI_ICC_CENSUS_UNKNOWN_WRITERS_PRESENT;
    assert(yudi_icc_census_registry_summarize(&r, &summary) == 0);
    assert(summary.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN_WRITERS_PRESENT);
    r.unknown_writers = YUDI_ICC_CENSUS_UNKNOWN;
    assert(yudi_icc_census_registry_summarize(&r, &summary) == 0);
    assert(summary.send_allowed == 0);
    assert(summary.real_ddr_commit == 0);
    assert(summary.absolute_commit_allowed == 0);

    unknown = writer(99, YUDI_ICC_CENSUS_RSC_APPS, 0,
                     YUDI_ICC_CENSUS_WRITER_UNKNOWN_KIND);
    unknown.static_known = 0;
    assert(yudi_icc_census_registry_add(&r, &unknown) ==
           YUDI_ICC_CENSUS_ERR_UNKNOWN_WRITER);
    assert(r.count == 4);
    {
        YudiIccCensusWriter duplicate =
            writer(YUDI_ICC_CENSUS_WRITER_KEYBOARD,
                   YUDI_ICC_CENSUS_RSC_APPS, 0,
                   YUDI_ICC_CENSUS_WRITER_DIRECT_RPMH);
        assert(yudi_icc_census_registry_add(&r, &duplicate) ==
               YUDI_ICC_CENSUS_ERR_DUPLICATE);
    }
}

static void test_identity_rejects_cross_session_and_replayed_sequence(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusWrite w = write_record(20);
    YudiIccCensusClassification c;

    memset(&ledger, 0, sizeof(ledger));
    memcpy(ledger.boot_session, session, 16);
    ledger.last_sequence = 19;
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) == 0);
    assert(c.identity_ok == 1);
    assert(c.valid == 1);
    assert(ledger.last_sequence == 20);

    w.identity.read_sequence = 20;
    memset(&c, 0xA5, sizeof(c));
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) ==
           YUDI_ICC_CENSUS_ERR_STALE);
    assert(c.valid == 0 && c.stale_sequence == 1);

    w.identity.read_sequence = 21;
    memcpy(w.identity.boot_session, other_session, 16);
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) ==
           YUDI_ICC_CENSUS_ERR_SESSION);
    assert(c.valid == 0 && c.session_ok == 0);
}

static void test_unknown_owner_generation_and_writer_stay_unknown(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusLock l;
    YudiIccCensusSummary summary;

    memset(&ledger, 0, sizeof(ledger));
    memcpy(ledger.boot_session, session, 16);
    ledger.last_sequence = 9;
    ledger.current_generation = 7;
    l = lock_record(10);
    l.ownership = YUDI_ICC_CENSUS_UNKNOWN;
    l.generation = YUDI_ICC_CENSUS_UNKNOWN;
    assert(yudi_icc_census_classify_lock(&ledger, &l, &summary) == 0);
    assert(summary.ownership_current == 0);
    assert(summary.rsc_generation_valid == 0);
    assert(summary.unified_lock_held == 1);
    assert(summary.cross_voter_order_valid == 1);
    assert(summary.commit_eligible == 0);
    assert(summary.send_allowed == 0);

    memset(&ledger, 0, sizeof(ledger));
    memcpy(ledger.boot_session, session, 16);
    ledger.current_generation = 7;
    l = lock_record(1);
    l.unified_lock = YUDI_ICC_CENSUS_OBSERVED;
    l.cross_voter_order = YUDI_ICC_CENSUS_UNKNOWN;
    assert(yudi_icc_census_classify_lock(&ledger, &l, &summary) == 0);
    assert(summary.unified_lock_held == 1);
    assert(summary.cross_voter_order_valid == 0);
    assert(summary.commit_eligible == 0);

    l = lock_record(2);
    l.writer_id = 0;
    l.unknown_writer_present = 1;
    assert(yudi_icc_census_classify_lock(&ledger, &l, &summary) == 0);
    assert(summary.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN_WRITERS_PRESENT);
    assert(summary.all_writers_current == 0);
    assert(summary.commit_eligible == 0);

    l = lock_record(2);
    assert(yudi_icc_census_classify_lock(&ledger, &l, &summary) ==
           YUDI_ICC_CENSUS_ERR_STALE);
}

static void test_partial_cleanup_and_old_generation_block_completion(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusWrite w;
    YudiIccCensusClassification c;

    memset(&ledger, 0, sizeof(ledger));
    memcpy(ledger.boot_session, session, 16);
    ledger.current_generation = 7;
    w = write_record(1);
    w.cleanup.state = YUDI_ICC_CENSUS_FAILED;
    w.cleanup.rc = -5;
    w.cleaned_commands = 0;
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) == 0);
    assert(c.submission == YUDI_ICC_CENSUS_SUBMITTED);
    assert(c.payload_complete == 1);
    assert(c.complete == 0);
    assert(c.cleanup_ok == 0);
    assert(c.retained == 1);
    assert(c.commit_eligible == 0);

    memset(&ledger, 0, sizeof(ledger));
    memcpy(ledger.boot_session, session, 16);
    ledger.current_generation = 7;
    w = write_record(1);
    w.observed_generation = 6;
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) == 0);
    assert(c.generation_current == 0);
    assert(c.payload_complete == 1);
    assert(c.complete == 1);
    assert(c.commit_eligible == 0);
    assert(c.retained == 1);

    memset(&ledger, 0, sizeof(ledger));
    memcpy(ledger.boot_session, session, 16);
    ledger.current_generation = 7;
    w = write_record(1);
    w.freshness = YUDI_ICC_CENSUS_FRESH_CURRENT;
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) == 0);
    assert(c.commit_eligible == 1);

    ledger.last_sequence = 0;
    w = write_record(2);
    w.freshness = YUDI_ICC_CENSUS_FRESH_READ_STABLE_ONLY;
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) == 0);
    assert(c.freshness_current == 0);
    assert(c.commit_eligible == 0);
}

static void test_send_return_mapping_never_guesses_not_submitted_after_write(void)
{
    YudiIccCensusWrite w;
    YudiIccCensusClassification c;

    w = write_record(1);
    w.transport_rc = -1;
    w.transport_calls = 0;
    w.selection.state = YUDI_ICC_CENSUS_OBSERVED;
    w.msgid_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.addr_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.data_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.command_enable = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.wait_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.trigger = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.completion = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.cleanup = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
    assert(c.submission == YUDI_ICC_CENSUS_NOT_SUBMITTED);
    assert(c.safe_reject == 1);

    w = write_record(2);
    w.transport_rc = -3;
    w.addr_write = phase(YUDI_ICC_CENSUS_UNKNOWN);
    w.trigger = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
    assert(c.submission == YUDI_ICC_CENSUS_UNKNOWN);
    assert(c.safe_reject == 0);
    assert(c.retained == 1);

    w = write_record(3);
    w.transport_rc = -5;
    w.completion.state = YUDI_ICC_CENSUS_FAILED;
    w.cleanup.state = YUDI_ICC_CENSUS_NOT_ATTEMPTED;
    w.cleaned_commands = 0;
    w.complete_commands = 1;
    w.expected_commands = 2;
    assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
    assert(c.submission == YUDI_ICC_CENSUS_SUBMISSION_UNKNOWN);
    assert(c.complete == 0);
    assert(c.retained == 1);
    assert(c.safe_reject == 0);
    assert(c.timeout == 1);

    w = write_record(4);
    w.transport_rc = 3;
    w.transport_calls = 1;
    w.submission_reported = 1;
    w.transport_submission = YUDI_ICC_CENSUS_NOT_SUBMITTED;
    w.msgid_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.addr_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.data_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.command_enable = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.wait_write = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.trigger = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.completion = phase(YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    w.complete_commands = 0;
    w.cleaned_commands = 1;
    assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
    assert(c.submission == YUDI_ICC_CENSUS_NOT_SUBMITTED);
    assert(c.safe_reject == 1);
    assert(c.retained == 0);

    w = write_record(5);
    w.transport_rc = 3;
    w.submission_reported = 1;
    w.transport_submission = YUDI_ICC_CENSUS_SUBMITTED;
    w.complete_commands = 0;
    w.cleaned_commands = 0;
    assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
    assert(c.protocol_error == 1);
    assert(c.safe_reject == 0);
    assert(c.retained == 1);
}

static void test_floor_provenance_does_not_upgrade_explicit_zero(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusFloorSnapshot snapshot;
    YudiIccCensusFloor floors[3];
    YudiIccCensusSummary summary;

    init_ledger(&ledger);
    snapshot = floor_snapshot(20);
    floors[0] = floor_node(565, YUDI_ICC_CENSUS_FLOOR_EXPLICIT_ZERO);
    floors[1] = floor_node(566, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
    floors[1].runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
    floors[2] = floor_node(567, YUDI_ICC_CENSUS_FLOOR_STOCK_ZERO_PATH);
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, floors, 3,
                                           &summary) == 0);
    assert(summary.floor_nodes == 3);
    assert(summary.floor_runtime_current == 0);
    assert(summary.floor_stock_zero_equivalent == 0);
    assert(summary.floor_unresolved_nodes == 2);
    assert(summary.floor_source_ready == 0);
    assert(summary.commit_eligible == 0);

    floors[2].stock_path_verified = 1;
    floors[2].stock_evidence_current = 1;
    snapshot.identity.read_sequence = 21;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, floors, 3,
                                           &summary) == 0);
    assert(summary.floor_stock_zero_equivalent_nodes == 1);
    assert(summary.floor_runtime_observed_nodes == 1);
    assert(summary.floor_unresolved_nodes == 1);
    assert(summary.floor_runtime_current == 0);
    assert(summary.floor_source_ready == 0);
    assert(summary.send_allowed == 0);

    /* runtime provenance alone is not an observation. */
    init_ledger(&ledger);
    snapshot = floor_snapshot(30);
    floors[0] = floor_node(565, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
    floors[0].runtime_observed = YUDI_ICC_CENSUS_UNKNOWN;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floors[0], 1,
                                           &summary) == 0);
    assert(summary.floor_runtime_observed_nodes == 0);
    assert(summary.floor_unresolved_nodes == 1);
    assert(summary.floor_source_ready == 0 && ledger.floor_ready == 0);

    /* The explicit_zero label cannot be upgraded by the observation flag. */
    snapshot.identity.read_sequence = 31;
    floors[0] = floor_node(565, YUDI_ICC_CENSUS_FLOOR_EXPLICIT_ZERO);
    floors[0].runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floors[0], 1,
                                           &summary) == 0);
    assert(summary.floor_runtime_observed_nodes == 0);
    assert(summary.floor_unresolved_nodes == 1);
    assert(summary.floor_source_ready == 0);
}

static void test_floor_snapshot_is_required_for_lock_eligibility(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusLock lock;
    YudiIccCensusSummary summary;

    init_ledger(&ledger);
    lock = eligible_lock(1);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(summary.commit_eligible == 0);

    /* Even a previously accepted isolated floor cannot authorize this lock. */
    {
        YudiIccCensusFloorSnapshot snapshot = floor_snapshot(20);
        YudiIccCensusFloor floor =
            floor_node(565, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
        floor.runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
        assert(yudi_icc_census_classify_floors(NULL, &snapshot, &floor, 1,
                                               &summary) == 0);
        assert(summary.floor_bound == 0);
        assert(summary.commit_eligible == 0);
    }
    lock.identity.read_sequence = 2;
    lock.rsc_generation = 92;
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(summary.commit_eligible == 0);
}

static void test_floor_lock_identity_and_generation_mismatches_block(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusFloorSnapshot snapshot;
    YudiIccCensusFloor floor;
    YudiIccCensusLock lock;
    YudiIccCensusSummary summary;

    /* Floor and lock sessions must match the bound ledger. */
    init_ledger(&ledger);
    snapshot = floor_snapshot(10);
    floor = floor_node(565, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
    floor.runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
    memcpy(snapshot.identity.boot_session, other_session, 16);
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) ==
           YUDI_ICC_CENSUS_ERR_SESSION);
    assert(ledger.last_sequence == 0 && ledger.floor_valid == 0);

    snapshot = floor_snapshot(10);
    snapshot.ledger_generation = 6;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(ledger.floor_ready == 0 && ledger.last_sequence == 10);

    snapshot = floor_snapshot(11);
    snapshot.ledger_generation = snapshot.observed_generation = 7;
    snapshot.rsc_generation_valid = YUDI_ICC_CENSUS_OBSERVED;
    snapshot.rsc_generation = 91;
    floor.domain = YUDI_ICC_CENSUS_RSC_DISPLAY;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(ledger.floor_ready == 0 && ledger.last_sequence == 11);

    /* A matching floor followed by mismatched lock generations. */
    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    lock = eligible_lock(11);
    lock.rsc_generation = 92;
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(summary.commit_eligible == 0);
    assert(ledger.last_sequence == 11);

    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    lock = eligible_lock(11);
    lock.observed_generation = 6;
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.commit_eligible == 0);

    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    lock = eligible_lock(11);
    lock.ledger_generation = 6;
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.commit_eligible == 0);

    /* Different session and stale lock sequence are identity failures. */
    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    lock = eligible_lock(11);
    memcpy(lock.identity.boot_session, other_session, 16);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) ==
           YUDI_ICC_CENSUS_ERR_SESSION);
    assert(ledger.last_sequence == 10);
    lock = eligible_lock(10);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) ==
           YUDI_ICC_CENSUS_ERR_STALE);
    assert(ledger.last_sequence == 10);
}

static void test_old_floor_replay_does_not_advance_high_water(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusFloorSnapshot snapshot;
    YudiIccCensusFloor floor;
    YudiIccCensusSummary summary;

    init_ledger(&ledger);
    ledger.last_sequence = 9;
    floor = floor_node(565, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
    floor.runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
    snapshot = floor_snapshot(10);
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) == 0);
    assert(ledger.last_sequence == 10 && ledger.floor_ready == 1);
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) ==
           YUDI_ICC_CENSUS_ERR_STALE);
    assert(ledger.last_sequence == 10 && ledger.floor_ready == 1);
    snapshot.identity.read_sequence = 0;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) ==
           YUDI_ICC_CENSUS_ERR_STALE);
    assert(ledger.last_sequence == 10);
}

static void test_new_unresolved_or_stale_floor_invalidates_old_lock(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusFloorSnapshot snapshot;
    YudiIccCensusFloor floor;
    YudiIccCensusLock lock;
    YudiIccCensusSummary summary;

    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    snapshot = floor_snapshot(11);
    floor = floor_node(565, YUDI_ICC_CENSUS_FLOOR_EXPLICIT_ZERO);
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(ledger.floor_ready == 0 && ledger.last_sequence == 11);
    lock = eligible_lock(12);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(summary.commit_eligible == 0);

    /* A generation change also makes the previous snapshot unusable. */
    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    ledger.current_generation = 8;
    lock = eligible_lock(11);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.commit_eligible == 0);

    /* A stale-generation replacement is accepted as an observation but not
     * current floor evidence, and it must clear the prior ready state. */
    snapshot = floor_snapshot(12);
    floor = floor_node(565, YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED);
    floor.runtime_observed = YUDI_ICC_CENSUS_OBSERVED;
    assert(yudi_icc_census_classify_floors(&ledger, &snapshot, &floor, 1,
                                           &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(ledger.floor_ready == 0 && ledger.last_sequence == 12);
    lock = eligible_lock(13);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.commit_eligible == 0);
}

static void test_valid_floor_then_higher_lock_can_be_eligible(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusLock lock;
    YudiIccCensusSummary summary;

    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    lock = eligible_lock(11);
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.floor_bound == 1 && summary.floor_source_ready == 1);
    assert(summary.unknown_writers == YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS);
    assert(summary.all_writers_current == 1);
    assert(summary.commit_eligible == 1);
    assert(summary.send_allowed == 0);
    assert(summary.real_ddr_commit == 0);
    assert(summary.absolute_commit_allowed == 0);

    /* Clearing the bound current generation invalidates even a newer lock. */
    lock = eligible_lock(12);
    ledger.current_generation = 0;
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.commit_eligible == 0);

    /* A different lock domain cannot reuse the apps floor snapshot. */
    init_ledger(&ledger);
    accept_runtime_floor(&ledger, 10, &summary);
    lock = eligible_lock(12);
    lock.domain = YUDI_ICC_CENSUS_RSC_DISPLAY;
    lock.voter_index = 1;
    assert(yudi_icc_census_classify_lock(&ledger, &lock, &summary) == 0);
    assert(summary.floor_source_ready == 0);
    assert(summary.commit_eligible == 0);
}

static void test_zero_identity_and_zero_generation_never_match(void)
{
    YudiIccCensusLedger ledger;
    YudiIccCensusWrite w = write_record(1);
    YudiIccCensusLock l = eligible_lock(1);
    YudiIccCensusClassification c;
    YudiIccCensusSummary summary;

    memset(&ledger, 0, sizeof(ledger));
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) ==
           YUDI_ICC_CENSUS_ERR_SESSION);
    assert(c.bound == 0 && c.session_ok == 0 && ledger.last_sequence == 0);
    assert(yudi_icc_census_classify_lock(&ledger, &l, &summary) ==
           YUDI_ICC_CENSUS_ERR_SESSION);

    init_ledger(&ledger);
    memset(w.identity.boot_session, 0, 16);
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) ==
           YUDI_ICC_CENSUS_ERR_SESSION);
    assert(c.bound == 1 && c.session_ok == 0);

    w = write_record(1);
    ledger.current_generation = 0;
    assert(yudi_icc_census_classify_write(&ledger, &w, &c) == 0);
    assert(c.generation_current == 0 && c.commit_eligible == 0);

    l = eligible_lock(2);
    assert(yudi_icc_census_classify_lock(&ledger, &l, &summary) == 0);
    assert(summary.commit_eligible == 0);

    /* Isolated transport classification remains useful but unbound. */
    assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
    assert(c.bound == 0 && c.commit_eligible == 0);
    assert(yudi_icc_census_classify_lock(NULL, &l, &summary) == 0);
    assert(summary.floor_bound == 0 && summary.commit_eligible == 0);
}

static void test_every_phase_requires_observed_success(void)
{
    static const struct {
        const char *name;
        size_t offset;
    } phases[] = {
        {"selection", offsetof(YudiIccCensusWrite, selection)},
        {"msgid", offsetof(YudiIccCensusWrite, msgid_write)},
        {"addr", offsetof(YudiIccCensusWrite, addr_write)},
        {"data", offsetof(YudiIccCensusWrite, data_write)},
        {"command_enable", offsetof(YudiIccCensusWrite, command_enable)},
        {"wait", offsetof(YudiIccCensusWrite, wait_write)},
        {"trigger", offsetof(YudiIccCensusWrite, trigger)},
        {"completion", offsetof(YudiIccCensusWrite, completion)},
        {"cleanup", offsetof(YudiIccCensusWrite, cleanup)},
    };
    const uint8_t bad_states[] = {
        YUDI_ICC_CENSUS_UNKNOWN,
        YUDI_ICC_CENSUS_NOT_ATTEMPTED,
        YUDI_ICC_CENSUS_OBSERVED,
    };

    for (unsigned i = 0; i < sizeof(phases) / sizeof(phases[0]); ++i) {
        for (unsigned j = 0; j < 3; ++j) {
            YudiIccCensusWrite w = write_record(1);
            YudiIccCensusPhase *p = (YudiIccCensusPhase *)
                ((unsigned char *)&w + phases[i].offset);
            YudiIccCensusClassification c;
            p->state = bad_states[j];
            if (bad_states[j] == YUDI_ICC_CENSUS_OBSERVED) p->rc = -7;
            if (!strcmp(phases[i].name, "cleanup")) w.cleaned_commands = 0;
            assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
            if (!strcmp(phases[i].name, "cleanup")) {
                assert(c.payload_complete == 1);
                assert(c.cleanup_ok == 0);
            } else {
                assert(c.payload_complete == 0);
            }
            assert(c.complete == 0);
            assert(c.commit_eligible == 0);
        }
    }

    {
        YudiIccCensusWrite w = write_record(1);
        YudiIccCensusClassification c;
        w.complete_commands = 0;
        assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
        assert(c.payload_complete == 0 && c.complete == 0);
        w = write_record(1);
        w.cleaned_commands = 0;
        assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
        assert(c.payload_complete == 1 && c.cleanup_ok == 0 && c.complete == 0);
        w = write_record(1);
        w.expected_commands = 0;
        assert(yudi_icc_census_classify_write(NULL, &w, &c) == 0);
        assert(c.payload_complete == 0 && c.complete == 0);
    }
}

static void test_independent_output_domain_does_not_change_stage30(void)
{
    assert(strcmp(YUDI_ICC_CENSUS_DOMAIN, "yudi-icc-census-v1") == 0);
    assert(strcmp(YUDI_ICC_CENSUS_STAGE30_DOMAIN,
                  "yudi-icc-sampler-v1") == 0);
    assert(strcmp(YUDI_ICC_CENSUS_STAGE30_DOMAIN,
                  YUDI_ICC_CENSUS_DOMAIN) != 0);
}

int main(void)
{
    test_registry_is_not_a_complete_system_enumeration();
    test_identity_rejects_cross_session_and_replayed_sequence();
    test_unknown_owner_generation_and_writer_stay_unknown();
    test_partial_cleanup_and_old_generation_block_completion();
    test_send_return_mapping_never_guesses_not_submitted_after_write();
    test_floor_provenance_does_not_upgrade_explicit_zero();
    test_floor_snapshot_is_required_for_lock_eligibility();
    test_floor_lock_identity_and_generation_mismatches_block();
    test_old_floor_replay_does_not_advance_high_water();
    test_new_unresolved_or_stale_floor_invalidates_old_lock();
    test_valid_floor_then_higher_lock_can_be_eligible();
    test_zero_identity_and_zero_generation_never_match();
    test_every_phase_requires_observed_success();
    test_independent_output_domain_does_not_change_stage30();
    puts("PASS: ICC known-writer/lock/floor census preserves UNKNOWN and blocks replay");
    return 0;
}
