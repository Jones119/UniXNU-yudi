/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <stddef.h>
#include "yudi_icc_census.h"

static void census_zero(void *p, unsigned n)
{
    unsigned char *b = (unsigned char *)p;
    for (unsigned i = 0; i < n; ++i) b[i] = 0;
}

static int census_zero_session(const uint8_t session[16])
{
    unsigned combined = 0;
    for (unsigned i = 0; i < 16; ++i) combined |= session[i];
    return combined == 0;
}

static int census_same_session(const uint8_t a[16], const uint8_t b[16])
{
    unsigned different = 0;
    for (unsigned i = 0; i < 16; ++i) different |= a[i] ^ b[i];
    return different == 0;
}

static int census_identity(YudiIccCensusLedger *ledger,
                           const YudiIccCensusIdentity *identity,
                           YudiIccCensusClassification *out)
{
    out->valid = 0;
    out->bound = ledger != NULL &&
                 !census_zero_session(ledger->boot_session);
    out->identity_ok = 0;
    out->session_ok = 0;
    if (!ledger) {
        /* Isolated transport classification has no replay/session authority
         * and can never contribute to a commit decision. */
        out->valid = 1;
        out->identity_ok = 1;
        out->session_ok = 1;
        return YUDI_ICC_CENSUS_OK;
    }
    if (census_zero_session(ledger->boot_session) ||
        census_zero_session(identity->boot_session) ||
        !census_same_session(ledger->boot_session, identity->boot_session))
        return YUDI_ICC_CENSUS_ERR_SESSION;
    out->session_ok = 1;
    if (!identity->read_sequence ||
        identity->read_sequence <= ledger->last_sequence) {
        out->stale_sequence = 1;
        return YUDI_ICC_CENSUS_ERR_STALE;
    }
    out->valid = 1;
    out->identity_ok = 1;
    return YUDI_ICC_CENSUS_OK;
}

static void census_accept_sequence(YudiIccCensusLedger *ledger,
                                   uint32_t sequence)
{
    if (ledger) ledger->last_sequence = sequence;
}

int yudi_icc_census_registry_known_init(YudiIccCensusRegistry *r)
{
    static const struct {
        uint32_t id, domain, voter, kind;
        const char *name;
        const char *evidence;
    } known[] = {
        {YUDI_ICC_CENSUS_WRITER_KEYBOARD, YUDI_ICC_CENSUS_RSC_APPS, 0,
         YUDI_ICC_CENSUS_WRITER_DIRECT_RPMH, "keyboard-ldo12-ldo13",
         "YudiKeyboardProbe.cpp: direct TCS selection/write/trigger/poll/cleanup; route28d runtime ack"},
        {YUDI_ICC_CENSUS_WRITER_DISPLAY_VOTER1, YUDI_ICC_CENSUS_RSC_DISPLAY, 1,
         YUDI_ICC_CENSUS_WRITER_DISPLAY, "display-voter1",
         "stock FDT establishes independent display RSC geometry; XNU writer inventory incomplete"},
        {YUDI_ICC_CENSUS_WRITER_GPU_DIAGNOSTIC, YUDI_ICC_CENSUS_RSC_APPS, 0,
         YUDI_ICC_CENSUS_WRITER_READ_ONLY_DIAG, "gpu-rsc-diagnostic",
         "stage25/28/29/30 read-only command-db/RSC evidence; no ICC vote or send"},
        {YUDI_ICC_CENSUS_WRITER_FUTURE_DDR, YUDI_ICC_CENSUS_RSC_APPS, 0,
         YUDI_ICC_CENSUS_WRITER_FUTURE_ICC, "future-icc-ddr-commit",
         "yudi_icc_commit core/adapter exists; no real XNU transport installed"}
    };

    if (!r) return YUDI_ICC_CENSUS_ERR_INPUT;
    census_zero(r, sizeof(*r));
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
        YudiIccCensusWriter w;
        census_zero(&w, sizeof(w));
        w.id = known[i].id;
        w.domain = known[i].domain;
        w.voter_index = known[i].voter;
        w.kind = known[i].kind;
        w.static_known = 1;
        w.runtime_observed = YUDI_ICC_CENSUS_UNKNOWN;
        w.name = known[i].name;
        w.evidence = known[i].evidence;
        if (yudi_icc_census_registry_add(r, &w) != YUDI_ICC_CENSUS_OK)
            return YUDI_ICC_CENSUS_ERR_INPUT;
    }
    r->all_system_writers_complete = YUDI_ICC_CENSUS_UNKNOWN;
    r->unknown_writers = YUDI_ICC_CENSUS_UNKNOWN;
    return YUDI_ICC_CENSUS_OK;
}

int yudi_icc_census_registry_add(YudiIccCensusRegistry *r,
                                 const YudiIccCensusWriter *w)
{
    if (!r || !w) return YUDI_ICC_CENSUS_ERR_INPUT;
    if (!w->static_known || w->id == YUDI_ICC_CENSUS_WRITER_UNKNOWN ||
        w->kind == YUDI_ICC_CENSUS_WRITER_UNKNOWN_KIND ||
        w->domain > YUDI_ICC_CENSUS_RSC_DISPLAY || w->voter_index > 1)
        return YUDI_ICC_CENSUS_ERR_UNKNOWN_WRITER;
    for (unsigned i = 0; i < r->count; ++i)
        if (r->writers[i].id == w->id)
            return YUDI_ICC_CENSUS_ERR_DUPLICATE;
    if (r->count >= YUDI_ICC_CENSUS_MAX_WRITERS)
        return YUDI_ICC_CENSUS_ERR_FULL;
    r->writers[r->count++] = *w;
    return YUDI_ICC_CENSUS_OK;
}

static void census_summary_hard_limits(YudiIccCensusSummary *s)
{
    s->send_allowed = 0;
    s->real_ddr_commit = 0;
    s->absolute_commit_allowed = 0;
}

int yudi_icc_census_registry_summarize(const YudiIccCensusRegistry *r,
                                       YudiIccCensusSummary *s)
{
    if (!r || !s) return YUDI_ICC_CENSUS_ERR_INPUT;
    census_zero(s, sizeof(*s));
    s->static_known_writers = r->count;
    for (unsigned i = 0; i < r->count; ++i)
        if (r->writers[i].runtime_observed == YUDI_ICC_CENSUS_OBSERVED)
            ++s->runtime_observed_writers;
    s->all_system_writers_complete =
        r->all_system_writers_complete == YUDI_ICC_CENSUS_OBSERVED;
    s->unknown_writers = r->unknown_writers;
    s->all_writers_current = 0;
    s->commit_eligible = 0;
    census_summary_hard_limits(s);
    return YUDI_ICC_CENSUS_OK;
}

static int census_phase_ok(const YudiIccCensusPhase *p)
{
    return p->state == YUDI_ICC_CENSUS_OBSERVED && p->rc == 0;
}

static int census_words_not_attempted(const YudiIccCensusWrite *w)
{
    return w->msgid_write.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED &&
           w->addr_write.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED &&
           w->data_write.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED &&
           w->command_enable.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED &&
           w->wait_write.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED;
}

int yudi_icc_census_classify_write(YudiIccCensusLedger *ledger,
                                   const YudiIccCensusWrite *w,
                                   YudiIccCensusClassification *out)
{
    int rc;

    if (!w || !out) return YUDI_ICC_CENSUS_ERR_INPUT;
    census_zero(out, sizeof(*out));
    rc = census_identity(ledger, &w->identity, out);
    if (rc != YUDI_ICC_CENSUS_OK) return rc;

    out->generation_current =
        w->ledger_generation != 0 &&
        w->observed_generation == w->ledger_generation &&
        (!ledger || (ledger->current_generation != 0 &&
         w->observed_generation == ledger->current_generation));
    out->freshness_current =
        w->freshness == YUDI_ICC_CENSUS_FRESH_CURRENT;

    out->payload_complete =
        census_phase_ok(&w->selection) &&
        census_phase_ok(&w->msgid_write) &&
        census_phase_ok(&w->addr_write) &&
        census_phase_ok(&w->data_write) &&
        census_phase_ok(&w->command_enable) &&
        census_phase_ok(&w->wait_write) &&
        census_phase_ok(&w->trigger) &&
        census_phase_ok(&w->completion) &&
        w->complete_commands == w->expected_commands &&
        w->expected_commands != 0 && w->tcs_status != 0 &&
        w->transport_rc == 0;
    out->cleanup_ok = census_phase_ok(&w->cleanup) && w->cleanup_rc == 0 &&
                      w->cleaned_commands == w->expected_commands;
    out->complete = out->payload_complete && out->cleanup_ok &&
                    w->cleanup.state == YUDI_ICC_CENSUS_OBSERVED;

    if (w->transport_rc == -5 || w->completion.state == YUDI_ICC_CENSUS_FAILED)
        out->timeout = w->transport_rc == -5 || w->polls != 0;

    /* send_batch -1/-2 are pre-write argument/busy refusals. -3 occurs while
     * writing addresses and is NOT proof that no earlier word was written.
     * -5 follows trigger and remains UNKNOWN unless the transport explicitly
     * reported SUBMITTED or all completion bits prove a submitted payload. */
    if (w->submission_reported &&
        w->transport_submission == YUDI_ICC_CENSUS_SUBMITTED &&
        w->transport_rc == 3)
        out->protocol_error = 1;
    if (w->submission_reported &&
        w->transport_submission == YUDI_ICC_CENSUS_SUBMISSION_UNKNOWN &&
        w->transport_rc == 3)
        out->protocol_error = 1;

    if (w->submission_reported &&
        w->transport_submission == YUDI_ICC_CENSUS_NOT_SUBMITTED &&
        w->transport_rc == 3 && w->transport_calls <= 1 &&
        census_words_not_attempted(w) &&
        w->trigger.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED &&
        w->complete_commands == 0 && out->cleanup_ok &&
        out->generation_current && !out->protocol_error) {
        out->submission = YUDI_ICC_CENSUS_NOT_SUBMITTED;
        out->safe_reject = 1;
        out->retained = 0;
    } else if (w->transport_calls == 0 && w->transport_rc != 0 &&
               w->selection.state != YUDI_ICC_CENSUS_UNKNOWN &&
               census_words_not_attempted(w) &&
               w->trigger.state == YUDI_ICC_CENSUS_NOT_ATTEMPTED) {
        out->submission = YUDI_ICC_CENSUS_NOT_SUBMITTED;
        out->safe_reject = 1;
        out->retained = 0;
    } else if ((w->submission_reported &&
                w->transport_submission == YUDI_ICC_CENSUS_SUBMITTED) ||
               out->payload_complete) {
        out->submission = YUDI_ICC_CENSUS_SUBMITTED;
        out->retained = !out->complete;
    } else {
        out->submission = YUDI_ICC_CENSUS_SUBMISSION_UNKNOWN;
        out->retained = 1;
    }

    if (w->rsc_generation_valid == YUDI_ICC_CENSUS_FAILED ||
        w->transport_rc < -5)
        out->protocol_error = 1;

    /* A clean payload still cannot publish against stale generation, only
     * read-stable freshness or incomplete cleanup. */
    out->commit_eligible = ledger != NULL &&
                           ledger->current_generation != 0 &&
                           out->complete && out->generation_current &&
                           out->freshness_current &&
                           w->rsc_generation_valid == YUDI_ICC_CENSUS_OBSERVED &&
                           w->rsc_generation != 0 && !out->protocol_error;
    if (!out->commit_eligible && out->submission != YUDI_ICC_CENSUS_NOT_SUBMITTED)
        out->retained = 1;

    census_accept_sequence(ledger, w->identity.read_sequence);
    return YUDI_ICC_CENSUS_OK;
}

int yudi_icc_census_classify_lock(YudiIccCensusLedger *ledger,
                                  const YudiIccCensusLock *l,
                                  YudiIccCensusSummary *s)
{
    YudiIccCensusClassification identity;
    int rc;

    if (!l || !s) return YUDI_ICC_CENSUS_ERR_INPUT;
    census_zero(&identity, sizeof(identity));
    rc = census_identity(ledger, &l->identity, &identity);
    if (rc != YUDI_ICC_CENSUS_OK) return rc;

    s->ownership_current = l->ownership == YUDI_ICC_CENSUS_OBSERVED;
    s->rsc_generation_valid = l->generation == YUDI_ICC_CENSUS_OBSERVED &&
                              l->rsc_generation != 0;
    s->unified_lock_held = l->unified_lock == YUDI_ICC_CENSUS_OBSERVED;
    s->cross_voter_order_valid =
        l->cross_voter_order == YUDI_ICC_CENSUS_OBSERVED;
    s->unknown_writers = l->unknown_writer_present
        ? YUDI_ICC_CENSUS_UNKNOWN_WRITERS_PRESENT
        : (l->unknown_writers_absent == YUDI_ICC_CENSUS_OBSERVED
               ? YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS
               : YUDI_ICC_CENSUS_UNKNOWN_WRITERS);
    s->all_writers_current =
        l->all_writers_current == YUDI_ICC_CENSUS_OBSERVED &&
        s->unknown_writers == YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS;
    s->all_system_writers_complete = s->all_writers_current;

    s->floor_bound = ledger != NULL && ledger->floor_valid;
    s->floor_source_ready = 0;
    if (ledger && ledger->floor_valid && ledger->floor_ready &&
        l->identity.read_sequence > ledger->floor_sequence &&
        l->domain == ledger->floor_domain &&
        l->voter_index == ledger->floor_voter &&
        l->ledger_generation == ledger->floor_ledger_generation &&
        l->observed_generation == ledger->floor_observed_generation &&
        l->rsc_generation == ledger->floor_rsc_generation &&
        l->generation == YUDI_ICC_CENSUS_OBSERVED &&
        ledger->floor_rsc_generation_valid == YUDI_ICC_CENSUS_OBSERVED)
        s->floor_source_ready = 1;

    s->commit_eligible = ledger != NULL && ledger->current_generation != 0 &&
                         s->ownership_current && s->rsc_generation_valid &&
                         s->unified_lock_held && s->cross_voter_order_valid &&
                         s->all_writers_current && s->floor_source_ready &&
                         l->ledger_generation != 0 &&
                         l->observed_generation == l->ledger_generation &&
                         l->observed_generation == ledger->current_generation;
    census_summary_hard_limits(s);
    census_accept_sequence(ledger, l->identity.read_sequence);
    return YUDI_ICC_CENSUS_OK;
}

int yudi_icc_census_classify_floors(YudiIccCensusLedger *ledger,
                                    const YudiIccCensusFloorSnapshot *snapshot,
                                    const YudiIccCensusFloor *floors,
                                    unsigned count,
                                    YudiIccCensusSummary *s)
{
    YudiIccCensusClassification identity;
    unsigned generation_current, nodes_domain_match = 1;
    int rc;

    if (!s || !snapshot || (!floors && count))
        return YUDI_ICC_CENSUS_ERR_INPUT;
    census_zero(&identity, sizeof(identity));
    rc = census_identity(ledger, &snapshot->identity, &identity);
    if (rc != YUDI_ICC_CENSUS_OK) return rc;

    s->floor_nodes = count;
    s->floor_bound = ledger != NULL;
    s->floor_runtime_observed_nodes = 0;
    s->floor_stock_zero_equivalent_nodes = 0;
    s->floor_unresolved_nodes = 0;
    for (unsigned i = 0; i < count; ++i) {
        const YudiIccCensusFloor *f = &floors[i];
        if (f->domain != snapshot->domain || !f->node_id)
            nodes_domain_match = 0;
        if (f->provenance == YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED &&
            f->runtime_observed == YUDI_ICC_CENSUS_OBSERVED)
            ++s->floor_runtime_observed_nodes;
        else if (f->provenance == YUDI_ICC_CENSUS_FLOOR_STOCK_ZERO_PATH &&
                 f->stock_path_verified && f->stock_evidence_current)
            ++s->floor_stock_zero_equivalent_nodes;
        else
            ++s->floor_unresolved_nodes;
    }
    generation_current = snapshot->ledger_generation != 0 &&
        snapshot->observed_generation == snapshot->ledger_generation &&
        (!ledger || (ledger->current_generation != 0 &&
         snapshot->observed_generation == ledger->current_generation));
    s->floor_runtime_current = count != 0 &&
        s->floor_runtime_observed_nodes == count && generation_current;
    s->floor_stock_zero_equivalent = count != 0 &&
        s->floor_stock_zero_equivalent_nodes == count && generation_current;
    s->floor_source_ready = ledger != NULL && count != 0 && nodes_domain_match &&
        snapshot->domain <= YUDI_ICC_CENSUS_RSC_DISPLAY &&
        snapshot->voter_index <= 1 && generation_current &&
        snapshot->rsc_generation_valid == YUDI_ICC_CENSUS_OBSERVED &&
        snapshot->rsc_generation != 0 && s->floor_unresolved_nodes == 0 &&
        (s->floor_runtime_observed_nodes +
         s->floor_stock_zero_equivalent_nodes == count);
    /* Every accepted snapshot replaces the previous one, including an
     * unresolved/stale snapshot. Floor classification alone never commits. */
    s->commit_eligible = 0;
    census_summary_hard_limits(s);

    if (ledger) {
        ledger->floor_valid = 1;
        ledger->floor_ready = s->floor_source_ready;
        ledger->floor_sequence = snapshot->identity.read_sequence;
        ledger->floor_domain = snapshot->domain;
        ledger->floor_voter = snapshot->voter_index;
        ledger->floor_ledger_generation = snapshot->ledger_generation;
        ledger->floor_observed_generation = snapshot->observed_generation;
        ledger->floor_rsc_generation = snapshot->rsc_generation;
        ledger->floor_rsc_generation_valid = snapshot->rsc_generation_valid;
        census_accept_sequence(ledger, snapshot->identity.read_sequence);
    }
    return YUDI_ICC_CENSUS_OK;
}
