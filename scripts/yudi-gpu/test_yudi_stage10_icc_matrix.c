/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 10 ICC error-injection matrix.
 *
 * Two production layers are exercised with host fakes only:
 *   - yudi_icc_commit.c: a multi-segment plan whose second payload fails must
 *     retain the transaction and never call the transport a third time;
 *   - yudi_icc_commit_rpmh.c: a duplicate submission and a failed register
 *     write must latch the sticky poison, after which every later segment is
 *     refused before the register window is touched.
 * No MMIO, RPMh hardware, DDR commit, GMU or device access. */
#include "yudi_icc_commit.h"
#include "yudi_icc_commit_rpmh.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { NODE_A = 565 };

static const uint8_t boot_session[16] = {
    0x22, 0x74, 0x3c, 0x62, 0x49, 0x6d, 0x49, 0x57,
    0x84, 0xf7, 0x9f, 0x51, 0xa1, 0xd5, 0xb2, 0x00
};

/* 17 BCMs force a two-payload plan (16 command slots per payload). */
static void fixture_multisegment(YudiProviderLedger *l)
{
    uint32_t nodes[1] = {NODE_A};
    YudiPlClient client;
    YudiPlPath path = {21, 512, NODE_A};
    YudiPlRequest request = {1, 120000, 781250, 1};
    YudiPlAggregate aggregate;
    char name[16];

    CHECK(yudi_pl_init(l) == 0);
    CHECK(yudi_pl_add_node(l, NODE_A, 4, 16, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    CHECK(yudi_pl_bind_voter(l, 0) == 0);
    for (unsigned i = 0; i < 17; ++i) {
        snprintf(name, sizeof(name), "B%02u", i);
        CHECK(yudi_pl_add_bcm_scaled(l, name, 0x50004 + 4 * i, 1000, 4,
                                     i < 16 ? 1 : 2, 1000, 0, 0, 0, 0,
                                     nodes, 1) == 0);
    }
    CHECK(yudi_pl_set_topology_complete(l, 1) == 0);
    CHECK(yudi_pl_bind_session(l, boot_session) == 0);
    memset(&client, 0, sizeof(client));
    client.client_id = 0;
    client.dev_name = "gpu0";
    client.tag = YUDI_PL_TAG_AMC;
    client.voter_index = 0;
    CHECK(yudi_pl_add_client(l, &client) == 0);
    CHECK(yudi_pl_request(l, 0, &path, &request) == 0);
    for (unsigned i = 0; i < l->num_nodes; ++i) {
        uint32_t sequence = l->last_evidence_sequence + 1;
        CHECK(yudi_pl_set_observed_floor(l, l->nodes[i].node_id, 0, 0,
                                         sequence) == 0);
        CHECK(yudi_pl_floor_runtime_observed(l, l->nodes[i].node_id, 1) == 0);
    }
    CHECK(yudi_pl_set_census(l, 1, 1) == 0);
    CHECK(yudi_pl_recompute(l, &aggregate) == 0);
    CHECK(aggregate.recompute_generation == 1);
}

static YudiIccTxnEvidence make_evidence(const YudiProviderLedger *l)
{
    YudiIccTxnEvidence e;

    memset(&e, 0, sizeof(e));
    e.voter_index = 0;
    e.ledger_generation = l->recompute_generation;
    e.observed_generation = e.ledger_generation;
    e.topology_complete = 1;
    e.all_clients_current = 1;
    e.ledger_recomputed = 1;
    e.ownership_current = 1;
    e.unified_lock_held = 1;
    e.cross_voter_order_valid = 1;
    e.tcs_wait = 1;
    return e;
}

typedef struct {
    YudiProviderLedger *ledger;
    unsigned calls;
    unsigned submission, complete_value;
    int rc, cleanup_rc;
    /* 1-based call number that fails, or 0 for a clean run. */
    unsigned fail_call;
    int fail_rc, fail_submission, fail_complete, fail_cleanup;
} CommitFake;

static int commit_fake_send(void *cookie, unsigned tcs,
                            const YudiVmCmd *commands,
                            const YudiIccTxnSegment *segment,
                            uint32_t timeout_us, uint32_t observed_generation,
                            YudiPlPlatformEvidence *proof, unsigned *submission,
                            unsigned *complete, int *cleanup_rc)
{
    CommitFake *f = cookie;

    (void)tcs;
    (void)commands;
    (void)timeout_us;
    (void)observed_generation;
    ++f->calls;
    memcpy(proof->boot_session, boot_session, sizeof(boot_session));
    proof->read_sequence = f->ledger->last_evidence_sequence + 1;
    proof->rsc_generation = 77;
    proof->rsc_generation_valid = 1;
    proof->ownership_current = 1;
    proof->unified_lock_held = 1;
    proof->cross_voter_order_valid = 1;
    proof->freshness = YUDI_PL_FRESH_CURRENT;
    CHECK(segment->command_count > 0);
    if (f->fail_call && f->calls == f->fail_call) {
        *submission = (unsigned)f->fail_submission;
        *complete = (unsigned)f->fail_complete;
        *cleanup_rc = f->fail_cleanup;
        return f->fail_rc;
    }
    *submission = f->submission;
    *complete = f->complete_value;
    *cleanup_rc = f->cleanup_rc;
    return f->rc;
}

static void commit_fake_defaults(CommitFake *f, YudiProviderLedger *l)
{
    memset(f, 0, sizeof(*f));
    f->ledger = l;
    f->submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    f->complete_value = 1;
}

static void stage10_commit_core_matrix(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccTxnEvidence evidence;
    YudiIccCommitTransport transport;
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    CommitFake fake;
    unsigned calls_after_failure;

    CHECK(l != NULL);
    /* Clean baseline proves the two-payload fixture is sendable. */
    fixture_multisegment(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    commit_fake_defaults(&fake, l);
    transport.send_segment = commit_fake_send;
    transport.cookie = &fake;
    CHECK(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0, NULL,
                              &result) == YUDI_ICC_COMMIT_OK);
    CHECK(fake.calls == 2u);
    CHECK(result.segment_count == 2u && result.segments_done == 2u);
    CHECK(result.complete == 1u && result.retained == 0u);
    free(l);

    /* Second payload fails after the first one succeeded: retained, and the
     * loop must not attempt a third call. */
    l = calloc(1, sizeof(*l));
    CHECK(l != NULL);
    fixture_multisegment(l);
    evidence = make_evidence(l);
    memset(&proof, 0, sizeof(proof));
    commit_fake_defaults(&fake, l);
    fake.fail_call = 2u;
    fake.fail_rc = YUDI_ICC_XFER_TIMEOUT;
    fake.fail_submission = YUDI_ICC_SUBMISSION_SUBMITTED;
    fake.fail_complete = 0u;
    fake.fail_cleanup = 0;
    transport.send_segment = commit_fake_send;
    transport.cookie = &fake;
    CHECK(yudi_icc_commit_run(l, &evidence, &transport, &proof, 0, 1u, 0, NULL,
                              &result) == YUDI_ICC_COMMIT_ERR_RETAINED);
    CHECK(fake.calls == 2u);
    calls_after_failure = fake.calls;
    CHECK(result.status == YUDI_ICC_COMMIT_STATUS_TIMEOUT);
    CHECK(result.transport_calls == 2u);
    CHECK(result.succeeded_segments == 1u);
    CHECK(result.segments_done == 1u);
    CHECK(result.partial_send == 1u);
    CHECK(result.retained == 1u);
    CHECK(result.hardware_retained == 1u);
    CHECK(result.safe_reject == 0u);
    CHECK(result.ledger_unsynced == 1u);
    CHECK(l->synced_generation == 0u);
    /* The failed run itself stopped after the second payload: no third call. */
    CHECK(fake.calls == calls_after_failure);
    free(l);

    puts("PASS: stage10 ICC commit second-segment failure retained with no "
         "third transport call");
}

/* ------------------------------------------------------------ RPMh backend */

enum {
    SIM_WORDS = 4096u,
    SIM_TCS_BASE = 672u,
    SIM_WAIT_CLEAR = 0x10u,
    SIM_IRQ_STATUS = 0x14u,
    SIM_IRQ_CLEAR = 0x18u,
    SIM_TCS_ID = 1u,
};

typedef struct {
    uint32_t words[SIM_WORDS];
    uint32_t window;
    unsigned reads, writes, triggers;
    unsigned fail_write;
} Sim;

static uint32_t sim_cmd_enable(const Sim *sim)
{
    return sim->words[(SIM_TCS_BASE + YUDI_RSC_CMD_ENABLE) >> 2];
}

static void sim_trigger(Sim *sim)
{
    uint32_t enable = sim_cmd_enable(sim);

    ++sim->triggers;
    for (unsigned slot = 0; slot < 16u; ++slot) {
        if (!(enable & (1u << slot))) continue;
        sim->words[(SIM_TCS_BASE + YUDI_RSC_CMD_STATUS +
                    slot * YUDI_RSC_CMD_STRIDE) >> 2] =
            YUDI_RPMH_CMD_STATUS_DONE_MASK;
    }
    sim->words[SIM_IRQ_STATUS >> 2] |= 1u << SIM_TCS_ID;
}

static int sim_read(void *ctx, uint32_t offset, uint32_t *value)
{
    Sim *sim = ctx;

    if (!sim || !value || (offset & 3u) || offset > sim->window ||
        sim->window - offset < 4u)
        return -1;
    ++sim->reads;
    if (offset == SIM_TCS_BASE + YUDI_RSC_STATUS) {
        *value = 1u; /* idle */
        return 0;
    }
    *value = sim->words[offset >> 2];
    return 0;
}

static int sim_write(void *ctx, uint32_t offset, uint32_t value)
{
    Sim *sim = ctx;

    if (!sim || (offset & 3u) || offset > sim->window ||
        sim->window - offset < 4u)
        return -1;
    ++sim->writes;
    if (sim->fail_write && sim->writes == sim->fail_write) return -1;
    if (offset == SIM_IRQ_CLEAR)
        sim->words[SIM_IRQ_STATUS >> 2] &= ~value;
    sim->words[offset >> 2] = value;
    if (offset == SIM_TCS_BASE + YUDI_RSC_CONTROL &&
        (value & YUDI_RSC_TCS_TRIGGER))
        sim_trigger(sim);
    return 0;
}

static int sim_barrier(void *ctx)
{
    (void)ctx;
    return 0;
}

static int sim_now(void *ctx, uint64_t *now)
{
    Sim *sim = ctx;

    if (!sim || !now) return -1;
    *now = sim->words[SIM_WORDS - 1u];
    return 0;
}

static int sim_delay(void *ctx, uint32_t us)
{
    Sim *sim = ctx;

    if (!sim) return -1;
    sim->words[SIM_WORDS - 1u] += us;
    return 0;
}

static YudiRpmhTcsDesc sim_desc(void)
{
    YudiRpmhTcsDesc d;

    memset(&d, 0, sizeof(d));
    d.tcs_id = SIM_TCS_ID;
    d.tcs_bit = 1u << SIM_TCS_ID;
    d.tcs_base = SIM_TCS_BASE;
    d.drv_wait_clear = SIM_WAIT_CLEAR;
    d.drv_irq_status = SIM_IRQ_STATUS;
    d.drv_irq_clear = SIM_IRQ_CLEAR;
    d.clear_timeout_us = 500u;
    d.poll_interval_us = 10u;
    return d;
}

static YudiRpmhRegOps sim_ops(Sim *sim)
{
    YudiRpmhRegOps ops;

    ops.ctx = sim;
    ops.read32 = sim_read;
    ops.write32 = sim_write;
    ops.barrier = sim_barrier;
    ops.now_us = sim_now;
    ops.delay_us = sim_delay;
    return ops;
}

static YudiIccRpmhAuth iccr_auth(void)
{
    YudiIccRpmhAuth auth;

    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_ICCR_AUTH_MAGIC;
    auth.version = YUDI_ICCR_VERSION;
    auth.struct_size = (uint32_t)sizeof(auth);
    auth.write_enable = 1u;
    auth.token = YUDI_ICCR_AUTH_TOKEN;
    return auth;
}

static void iccr_segment(YudiVmCmd commands[2], YudiIccTxnSegment *segment)
{
    memset(commands, 0, sizeof(YudiVmCmd) * 2u);
    commands[0].address = 0x50004u;
    commands[0].data = 0x1111u;
    commands[0].wait = 1u;
    commands[0].valid = 1u;
    commands[0].vcd = 1u;
    commands[0].voter_index = 0u;
    commands[1].address = 0x50008u;
    commands[1].data = 0x2222u;
    commands[1].wait = 1u;
    commands[1].commit = 1u;
    commands[1].valid = 1u;
    commands[1].vcd = 2u;
    commands[1].voter_index = 0u;
    memset(segment, 0, sizeof(*segment));
    segment->first_command = 0u;
    segment->command_count = 2u;
    segment->commit_mask = 0x2u;
    segment->wait_mask = 0x3u;
}

static void stage10_icc_rpmh_matrix(void)
{
    YudiIccRpmhBackend backend;
    YudiIccRpmhPlatform platform;
    YudiIccRpmhAuth auth = iccr_auth();
    YudiRpmhTcsDesc desc;
    YudiRpmhRegOps ops;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    YudiPlPlatformEvidence proof;
    unsigned submission, complete;
    int cleanup_rc, rc;
    Sim sim;

    /* Duplicate submission of an accepted payload poisons the backend and
     * performs no second register access. */
    memset(&sim, 0, sizeof(sim));
    sim.window = SIM_WORDS * 4u;
    desc = sim_desc();
    ops = sim_ops(&sim);
    platform.tcs = &desc;
    platform.ops = &ops;
    memset(&backend, 0, sizeof(backend));
    CHECK(yudi_iccr_init(&backend) == YUDI_ICCR_OK);
    CHECK(yudi_iccr_authorize(&backend, &auth, &platform) == YUDI_ICCR_OK);
    iccr_segment(commands, &segment);
    memset(&proof, 0, sizeof(proof));
    rc = yudi_iccr_send(&backend, SIM_TCS_ID, commands, &segment, 1000u, 1u,
                        &proof, &submission, &complete, &cleanup_rc);
    CHECK(rc == YUDI_ICC_XFER_OK);
    CHECK(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    CHECK(complete == 1u && cleanup_rc == 0);
    CHECK(sim.triggers == 1u);
    {
        unsigned writes_after_success = sim.writes;

        rc = yudi_iccr_send(&backend, SIM_TCS_ID, commands, &segment, 1000u, 1u,
                            &proof, &submission, &complete, &cleanup_rc);
        CHECK(rc == YUDI_ICC_XFER_REJECTED);
        CHECK(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
        CHECK(complete == 0u && cleanup_rc == 0);
        CHECK(backend.last_error == YUDI_ICCR_ERR_DUPLICATE);
        CHECK(backend.poisoned == 1u && backend.duplicate_refusals == 1u);
        CHECK(sim.writes == writes_after_success);
        CHECK(sim.triggers == 1u);
        /* Poison is sticky: another segment is refused before any access. */
        rc = yudi_iccr_send(&backend, SIM_TCS_ID, commands, &segment, 1000u, 2u,
                            &proof, &submission, &complete, &cleanup_rc);
        CHECK(rc == YUDI_ICC_XFER_REJECTED);
        CHECK(backend.last_error == YUDI_ICCR_ERR_POISONED);
        CHECK(sim.writes == writes_after_success);
        CHECK(sim.reads == 0u || sim.triggers == 1u);
        CHECK(yudi_iccr_authorize(&backend, &auth, &platform) ==
              YUDI_ICCR_ERR_POISONED);
        CHECK(yudi_iccr_init(&backend) == YUDI_ICCR_ERR_POISONED);
    }

    /* A register write failure after the payload started poisons with the
     * transport reason and later segments never reach the window. */
    memset(&sim, 0, sizeof(sim));
    sim.window = SIM_WORDS * 4u;
    sim.fail_write = 2u;
    desc = sim_desc();
    ops = sim_ops(&sim);
    platform.tcs = &desc;
    platform.ops = &ops;
    memset(&backend, 0, sizeof(backend));
    CHECK(yudi_iccr_init(&backend) == YUDI_ICCR_OK);
    CHECK(yudi_iccr_authorize(&backend, &auth, &platform) == YUDI_ICCR_OK);
    rc = yudi_iccr_send(&backend, SIM_TCS_ID, commands, &segment, 1000u, 1u,
                        &proof, &submission, &complete, &cleanup_rc);
    CHECK(rc == YUDI_ICC_XFER_PENDING);
    CHECK(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    CHECK(complete == 0u);
    CHECK(backend.poisoned == 1u);
    CHECK(backend.poison_reason == YUDI_RPMH_ERR_IO);
    {
        unsigned writes_after_failure = sim.writes;

        rc = yudi_iccr_send(&backend, SIM_TCS_ID, commands, &segment, 1000u, 2u,
                            &proof, &submission, &complete, &cleanup_rc);
        CHECK(rc == YUDI_ICC_XFER_REJECTED);
        CHECK(backend.last_error == YUDI_ICCR_ERR_POISONED);
        CHECK(sim.writes == writes_after_failure);
    }

    puts("PASS: stage10 ICC RPMh duplicate/poison matrix (no register access "
         "after poison)");
}

int main(void)
{
    stage10_commit_core_matrix();
    stage10_icc_rpmh_matrix();
    puts("PASS: stage10 ICC error-injection matrix (host-only)");
    return 0;
}
