/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the gated ICC -> RPMh commit backend.
 *
 * A simulated RSC register window stands in for the real DRV window: the real
 * yudi_rpmh_transport.c drives it through the backend exactly as it would drive
 * yudi_rpmh_xnu.cpp. Nothing here touches a device, real MMIO, RPMh hardware,
 * DDR, CM3 or eligibility; the authorization switch and the poison are host
 * state only. */
#include "yudi_icc_commit_rpmh.h"
#include "yudi_provider_ledger.h"
#include "yudi_rpmh_adapter.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    SIM_WORDS = 4096u,
    SIM_TCS_BASE = 672u,
    SIM_WAIT_CLEAR = 0x10u,
    SIM_IRQ_STATUS = 0x14u,
    SIM_IRQ_CLEAR = 0x18u,
    SIM_TCS_ID = 1u,
};

enum SimMode {
    SIM_NORMAL = 0,
    SIM_NEVER_COMPLETE = 1,
    SIM_ISSUED_ONLY = 2,
    SIM_FIRST_ONLY = 3,
    SIM_NO_IRQ = 4,
};

typedef struct {
    uint32_t words[SIM_WORDS];
    uint32_t window;
    unsigned reads, writes, triggers;
    unsigned mode;
    unsigned busy;
    unsigned fail_write;
} Sim;

static uint32_t sim_control(const Sim *sim)
{
    return sim->words[(SIM_TCS_BASE + YUDI_RSC_CONTROL) >> 2];
}

static uint32_t sim_cmd_enable(const Sim *sim)
{
    return sim->words[(SIM_TCS_BASE + YUDI_RSC_CMD_ENABLE) >> 2];
}

static uint32_t sim_cmd_status(const Sim *sim, unsigned slot)
{
    return sim->words[(SIM_TCS_BASE + YUDI_RSC_CMD_STATUS +
                       slot * YUDI_RSC_CMD_STRIDE) >> 2];
}

static uint32_t sim_cmd_field(const Sim *sim, unsigned slot, uint32_t field)
{
    return sim->words[(SIM_TCS_BASE + field +
                       slot * YUDI_RSC_CMD_STRIDE) >> 2];
}

static void sim_trigger(Sim *sim)
{
    uint32_t enable = sim_cmd_enable(sim);
    unsigned first = 16u;

    ++sim->triggers;
    for (unsigned slot = 0; slot < 16u; ++slot) {
        uint32_t status;
        if (!(enable & (1u << slot))) continue;
        if (first == 16u) first = slot;
        switch (sim->mode) {
        case SIM_NEVER_COMPLETE:
            continue;
        case SIM_ISSUED_ONLY:
            status = YUDI_RPMH_CMD_STATUS_ISSUED;
            break;
        case SIM_FIRST_ONLY:
            status = slot == first
                         ? YUDI_RPMH_CMD_STATUS_DONE_MASK
                         : YUDI_RPMH_CMD_STATUS_ISSUED;
            break;
        default:
            status = YUDI_RPMH_CMD_STATUS_DONE_MASK;
            break;
        }
        sim->words[(SIM_TCS_BASE + YUDI_RSC_CMD_STATUS +
                    slot * YUDI_RSC_CMD_STRIDE) >> 2] = status;
    }
    if (sim->mode != SIM_NEVER_COMPLETE && sim->mode != SIM_NO_IRQ)
        sim->words[SIM_IRQ_STATUS >> 2] |= 1u << SIM_TCS_ID;
}

static int sim_read(void *ctx, uint32_t offset, uint32_t *value)
{
    Sim *sim = (Sim *)ctx;

    if (!sim || !value || (offset & 3u) || offset > sim->window ||
        sim->window - offset < 4u)
        return -1;
    ++sim->reads;
    if (offset == SIM_TCS_BASE + YUDI_RSC_STATUS) {
        *value = sim->busy ? 0u : 1u;
        return 0;
    }
    *value = sim->words[offset >> 2];
    return 0;
}

static int sim_write(void *ctx, uint32_t offset, uint32_t value)
{
    Sim *sim = (Sim *)ctx;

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

static int sim_now_us(void *ctx, uint64_t *now)
{
    Sim *sim = (Sim *)ctx;

    if (!sim || !now) return -1;
    *now = sim->words[SIM_WORDS - 1u];
    return 0;
}

static int sim_delay_us(void *ctx, uint32_t us)
{
    Sim *sim = (Sim *)ctx;

    if (!sim) return -1;
    sim->words[SIM_WORDS - 1u] += us;
    return 0;
}

static void sim_init(Sim *sim, unsigned mode)
{
    memset(sim, 0, sizeof(*sim));
    sim->window = SIM_WORDS * 4u;
    sim->mode = mode;
}

static void sim_ops(YudiRpmhRegOps *ops, Sim *sim)
{
    memset(ops, 0, sizeof(*ops));
    ops->ctx = sim;
    ops->read32 = sim_read;
    ops->write32 = sim_write;
    ops->barrier = sim_barrier;
    ops->now_us = sim_now_us;
    ops->delay_us = sim_delay_us;
}

static void sim_tcs(YudiRpmhTcsDesc *tcs)
{
    memset(tcs, 0, sizeof(*tcs));
    tcs->tcs_id = SIM_TCS_ID;
    tcs->tcs_bit = 1u << SIM_TCS_ID;
    tcs->tcs_base = SIM_TCS_BASE;
    tcs->drv_wait_clear = SIM_WAIT_CLEAR;
    tcs->drv_irq_status = SIM_IRQ_STATUS;
    tcs->drv_irq_clear = SIM_IRQ_CLEAR;
    tcs->clear_timeout_us = 500u;
    tcs->poll_interval_us = 5u;
}

static void sim_auth(YudiIccRpmhAuth *auth)
{
    memset(auth, 0, sizeof(*auth));
    auth->magic = YUDI_ICCR_AUTH_MAGIC;
    auth->version = YUDI_ICCR_VERSION;
    auth->struct_size = (uint32_t)sizeof(*auth);
    auth->write_enable = 1u;
    auth->token = YUDI_ICCR_AUTH_TOKEN;
}

static void fill_segment(YudiVmCmd commands[2], YudiIccTxnSegment *segment)
{
    memset(commands, 0, sizeof(YudiVmCmd) * 2u);
    commands[0].address = 0x50004u;
    commands[0].data = 0x180u;
    commands[0].commit = 1u;
    commands[1].address = 0x50000u;
    commands[1].data = 0x10u;
    commands[1].commit = 1u;
    commands[1].wait = 1u;
    memset(segment, 0, sizeof(*segment));
    segment->first_command = 0u;
    segment->command_count = 2u;
    segment->commit_mask = 3u;
    segment->wait_mask = 2u;
}

typedef struct {
    Sim sim;
    YudiRpmhTcsDesc tcs;
    YudiRpmhRegOps ops;
    YudiIccRpmhAuth auth;
    YudiIccRpmhPlatform platform;
    YudiIccRpmhBackend backend;
    YudiIccCommitTransport transport;
} Fixture;

static void fixture_init(Fixture *f, unsigned mode, int authorize)
{
    memset(f, 0, sizeof(*f));
    sim_init(&f->sim, mode);
    sim_tcs(&f->tcs);
    sim_ops(&f->ops, &f->sim);
    sim_auth(&f->auth);
    f->platform.tcs = &f->tcs;
    f->platform.ops = &f->ops;
    assert(yudi_iccr_init(&f->backend) == YUDI_ICCR_OK);
    assert(yudi_iccr_transport(&f->backend, &f->transport) == YUDI_ICCR_OK);
    if (authorize) {
        assert(yudi_iccr_authorize(&f->backend, &f->auth, &f->platform) ==
               YUDI_ICCR_OK);
    }
}

static int run_send(Fixture *f, const YudiVmCmd *commands,
                    const YudiIccTxnSegment *segment, uint32_t timeout_us,
                    uint32_t generation, unsigned *submission,
                    unsigned *complete, int *cleanup_rc)
{
    return f->transport.send_segment(
        f->transport.cookie, SIM_TCS_ID, commands, segment, timeout_us,
        generation, NULL, submission, complete, cleanup_rc);
}

/* Default state is read-only: no register access at all. */
static void test_read_only_default(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 99u, complete = 99u;
    int cleanup = 99;

    fixture_init(&f, SIM_NORMAL, 0);
    fill_segment(commands, &segment);
    assert(yudi_iccr_armed(&f.backend) == 0u);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
    assert(yudi_iccr_ddr_enabled() == 0u);
    assert(run_send(&f, commands, &segment, 5000u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(complete == 0u && cleanup == 0);
    assert(f.sim.reads == 0u && f.sim.writes == 0u);
    assert(f.backend.refused == 1u && f.backend.attempts == 1u);
    assert(f.backend.last_error == YUDI_ICCR_ERR_AUTH);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
}

/* The authorization switch needs every documented field and is one-shot. */
static void test_authorization_gate(void)
{
    Fixture f;
    YudiIccRpmhAuth auth;
    YudiIccRpmhPlatform platform;
    YudiRpmhRegOps broken;

    fixture_init(&f, SIM_NORMAL, 0);
    platform.tcs = &f.tcs;
    platform.ops = &f.ops;

    auth = f.auth;
    auth.magic ^= 1u;
    assert(yudi_iccr_authorize(&f.backend, &auth, &platform) ==
           YUDI_ICCR_ERR_INPUT);
    auth = f.auth;
    auth.token ^= 1u;
    assert(yudi_iccr_authorize(&f.backend, &auth, &platform) ==
           YUDI_ICCR_ERR_AUTH);
    auth = f.auth;
    auth.write_enable = 0u;
    assert(yudi_iccr_authorize(&f.backend, &auth, &platform) ==
           YUDI_ICCR_ERR_AUTH);
    auth = f.auth;
    auth.struct_size -= 4u;
    assert(yudi_iccr_authorize(&f.backend, &auth, &platform) ==
           YUDI_ICCR_ERR_INPUT);
    assert(yudi_iccr_authorize(&f.backend, &f.auth, NULL) ==
           YUDI_ICCR_ERR_INPUT);
    memset(&broken, 0, sizeof(broken));
    broken.write32 = sim_write;
    platform.ops = &broken;
    assert(yudi_iccr_authorize(&f.backend, &f.auth, &platform) ==
           YUDI_ICCR_ERR_PLATFORM);
    assert(yudi_iccr_armed(&f.backend) == 0u);

    platform.ops = &f.ops;
    assert(yudi_iccr_authorize(&f.backend, &f.auth, &platform) == YUDI_ICCR_OK);
    assert(yudi_iccr_armed(&f.backend) == 1u);
    assert(yudi_iccr_authorize(&f.backend, &f.auth, &platform) ==
           YUDI_ICCR_ERR_STATE);
}

/* Authorized success: real register writes, ACK/status masks and cleanup. */
static void test_authorized_success(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = -1;

    fixture_init(&f, SIM_NORMAL, 1);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 5000u, 7u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_OK);
    assert(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    assert(complete == 1u && cleanup == 0);
    assert(f.backend.submitted_segments == 1u);
    assert(f.backend.completed_segments == 1u);
    assert(f.backend.last_result.cleanup_complete == 1u);
    assert(f.sim.writes > 0u && f.sim.reads > 0u);
    assert(f.sim.triggers == 1u);
    /* Programmed command fields are the caller's bytes, not defaults. */
    assert(sim_cmd_field(&f.sim, 0u, YUDI_RSC_CMD_MSGID) ==
           YUDI_RPMH_ADAPTER_MSGID_WRITE);
    assert(sim_cmd_field(&f.sim, 0u, YUDI_RSC_CMD_ADDR) == 0x50004u);
    assert(sim_cmd_field(&f.sim, 0u, YUDI_RSC_CMD_DATA) == 0x180u);
    assert(sim_cmd_field(&f.sim, 1u, YUDI_RSC_CMD_MSGID) ==
           YUDI_RSC_MSGID_WRITE_WAIT);
    assert(sim_cmd_field(&f.sim, 1u, YUDI_RSC_CMD_ADDR) == 0x50000u);
    assert(sim_cmd_status(&f.sim, 0u) == YUDI_RPMH_CMD_STATUS_DONE_MASK);
    assert(sim_cmd_status(&f.sim, 1u) == YUDI_RPMH_CMD_STATUS_DONE_MASK);
    assert((sim_control(&f.sim) & YUDI_RSC_TCS_TRIGGER) == 0u);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
}

/* A repeated identical submission is refused and poisons the backend. */
static void test_duplicate_commit(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u, writes;
    int cleanup = 0;

    fixture_init(&f, SIM_NORMAL, 1);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 5000u, 9u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_OK);
    writes = f.sim.writes;
    submission = 0u;
    complete = 0u;
    assert(run_send(&f, commands, &segment, 5000u, 9u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(complete == 0u && cleanup == 0);
    assert(f.sim.writes == writes && f.sim.triggers == 1u);
    assert(f.backend.duplicate_refusals == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
    assert(f.backend.poison_reason == YUDI_ICCR_ERR_DUPLICATE);
    /* A different generation is a different plan, but poison is sticky. */
    assert(run_send(&f, commands, &segment, 5000u, 10u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
}

/* Bounded timeout: never reported as success, and the backend stays poisoned. */
static void test_timeout_retained(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NEVER_COMPLETE, 1);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 500u, 3u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_TIMEOUT);
    assert(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    assert(complete == 0u && cleanup == 0);
    assert(f.backend.last_result.retained == 1u);
    assert(f.sim.triggers == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
    assert(f.backend.transport_calls == 1u);
    assert(run_send(&f, commands, &segment, 500u, 3u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(f.backend.last_error == YUDI_ICCR_ERR_POISONED);
    assert(f.backend.transport_calls == 1u);
    assert(f.sim.triggers == 1u);
}

/* Complete status bits without the driver IRQ/idle evidence are unconfirmed. */
static void test_wrong_ack_unconfirmed(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NO_IRQ, 1);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 500u, 4u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_PENDING);
    assert(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    assert(complete == 0u);
    assert(f.backend.last_result.complete_mask == 3u);
    assert(f.backend.last_result.last_irq_status == 0u);
    assert(f.backend.ack_failures == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
}

/* Only ISSUED, or only the first command complete: partial, never success. */
static void test_partial_completion(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_ISSUED_ONLY, 1);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 500u, 5u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_TIMEOUT);
    assert(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    assert(complete == 0u);
    assert(f.backend.partial_completions == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);

    fixture_init(&f, SIM_FIRST_ONLY, 1);
    assert(run_send(&f, commands, &segment, 500u, 6u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_TIMEOUT);
    assert(complete == 0u);
    assert(f.backend.partial_completions == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
}

/* A write that fails mid-program is "may have been written", never a rejection. */
static void test_partial_write_io(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NORMAL, 1);
    fill_segment(commands, &segment);
    f.sim.fail_write = 6u;
    assert(run_send(&f, commands, &segment, 500u, 6u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_PENDING);
    assert(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    assert(complete == 0u);
    assert(f.backend.last_result.retained == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
}

/* Command completion with a failed cleanup is a FAILED commit, not success. */
static void test_cleanup_failure(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NORMAL, 1);
    fill_segment(commands, &segment);
    /* 15 program/pre-clear writes complete; the first cleanup write fails. */
    f.sim.fail_write = 16u;
    assert(run_send(&f, commands, &segment, 5000u, 8u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_OK);
    assert(submission == YUDI_ICC_SUBMISSION_SUBMITTED);
    assert(complete == 1u);
    assert(cleanup == YUDI_RPMH_ERR_CLEANUP);
    assert(f.backend.last_result.retained == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
    assert(f.backend.completed_segments == 0u);
}

/* A busy TCS is a deterministic pre-write refusal and does not poison. */
static void test_busy_prewrite_refusal(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NORMAL, 1);
    fill_segment(commands, &segment);
    f.sim.busy = 1u;
    assert(run_send(&f, commands, &segment, 500u, 2u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(complete == 0u);
    assert(f.sim.writes == 0u);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
    /* The transport stayed idle, so a later attempt is allowed and completes. */
    f.sim.busy = 0u;
    assert(run_send(&f, commands, &segment, 5000u, 2u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_OK);
    assert(complete == 1u);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
}

/* Malformed segments are refused before any register access. */
static void test_invalid_segments(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NORMAL, 1);
    fill_segment(commands, &segment);
    commands[1].voter_index = 1u;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    fill_segment(commands, &segment);
    commands[0].address = 0u;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    fill_segment(commands, &segment);
    segment.command_count = 0u;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    fill_segment(commands, &segment);
    segment.command_count = YUDI_ICCR_MAX_COMMANDS + 1u;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 0u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(f.backend.last_error == YUDI_ICCR_ERR_SEGMENT);
    assert(f.backend.transport_calls == 0u);
    /* The per-payload masks must agree with the command commit/wait flags. */
    fill_segment(commands, &segment);
    segment.commit_mask = 1u;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(f.sim.reads == 0u && f.sim.writes == 0u);
    assert(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(f.backend.last_error == YUDI_ICCR_ERR_SEGMENT);
    assert(f.backend.refused == 6u);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
}

/* A retained/busy transport is a real state error, never a silent reset. */
static void test_transport_state_refusal(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fill_segment(commands, &segment);
    fixture_init(&f, SIM_NORMAL, 1);
    f.backend.transport.state = YUDI_RPMH_STATE_RETAINED;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(f.backend.last_error == YUDI_ICCR_ERR_STATE);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
    assert(f.sim.reads == 0u && f.sim.writes == 0u);

    fixture_init(&f, SIM_NORMAL, 1);
    f.backend.transport.state = YUDI_RPMH_STATE_BUSY;
    assert(run_send(&f, commands, &segment, 500u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_REJECTED);
    assert(f.backend.last_error == YUDI_ICCR_ERR_STATE);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
    assert(f.sim.reads == 0u && f.sim.writes == 0u);
}

/* Poison and authorization survive re-initialization attempts. */
static void test_poison_sticky_over_init(void)
{
    Fixture f;
    YudiVmCmd commands[2];
    YudiIccTxnSegment segment;
    unsigned submission = 0u, complete = 0u;
    int cleanup = 0;

    fixture_init(&f, SIM_NEVER_COMPLETE, 1);
    fill_segment(commands, &segment);
    assert(run_send(&f, commands, &segment, 200u, 1u, &submission, &complete,
                    &cleanup) == YUDI_ICC_XFER_TIMEOUT);
    assert(yudi_iccr_poison(&f.backend, YUDI_ICCR_ERR_INPUT) ==
           YUDI_ICCR_ERR_POISONED);
    assert(f.backend.poison_reason == YUDI_RPMH_ERR_TIMEOUT);
    assert(yudi_iccr_init(&f.backend) == YUDI_ICCR_ERR_POISONED);
    assert(yudi_iccr_authorize(&f.backend, &f.auth, &f.platform) ==
           YUDI_ICCR_ERR_POISONED);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
}

/* ---- commit-core integration over the same gated backend ---- */

enum { NODE_A = 565, NODE_B = 566 };

static const uint8_t boot_session[16] = {
    0x22, 0x74, 0x3c, 0x62, 0x49, 0x6d, 0x49, 0x57,
    0x84, 0xf7, 0x9f, 0x51, 0xa1, 0xd5, 0xb2, 0x00
};

static void ledger_fixture(YudiProviderLedger *l)
{
    uint32_t a[1] = {NODE_A};
    uint32_t b[1] = {NODE_B};
    YudiPlClient client;
    YudiPlPath path_a = {21, 512, NODE_A};
    YudiPlPath path_b = {21, 512, NODE_B};
    YudiPlRequest request = {1, 120000, 781250, 1};
    YudiPlAggregate aggregate;

    assert(yudi_pl_init(l) == 0);
    assert(yudi_pl_add_node(l, NODE_A, 4, 16, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_add_node(l, NODE_B, 4, 4, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_bind_voter(l, 0) == 0);
    assert(yudi_pl_add_bcm_scaled(l, "SH0", 0x50004, 4200000, 64, 1, 1000,
                                  0, 0, 0, 0, a, 1) == 0);
    assert(yudi_pl_add_bcm_scaled(l, "MC0", 0x50008, 1000, 4, 2, 1000,
                                  0, 0, 0, 0, b, 1) == 0);
    assert(yudi_pl_add_bcm_scaled(l, "ACV", 0x5000c, 1000, 4, 3, 1000,
                                  8, 0, 0, 0, b, 1) == 0);
    assert(yudi_pl_set_topology_complete(l, 1) == 0);
    assert(yudi_pl_bind_session(l, boot_session) == 0);
    memset(&client, 0, sizeof(client));
    client.client_id = 0;
    client.dev_name = "gpu0";
    client.tag = YUDI_PL_TAG_AMC;
    client.voter_index = 0;
    assert(yudi_pl_add_client(l, &client) == 0);
    assert(yudi_pl_request(l, 0, &path_a, &request) == 0);
    assert(yudi_pl_request(l, 0, &path_b, &request) == 0);
    for (unsigned i = 0; i < l->num_nodes; ++i) {
        uint32_t sequence = l->last_evidence_sequence + 1;
        assert(sequence != 0);
        assert(yudi_pl_set_observed_floor(l, l->nodes[i].node_id, 0, 0,
                                          sequence) == 0);
        assert(yudi_pl_floor_runtime_observed(l, l->nodes[i].node_id, 1) == 0);
    }
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &aggregate) == 0);
    assert(aggregate.recompute_generation == 1);
    assert(aggregate.current_shared_aggregate == 1);
}

/* 17 BCMs in two VCD groups: the plan needs two payloads (>16 commands). */
static void ledger_multisegment_fixture(YudiProviderLedger *l)
{
    uint32_t nodes[1] = {NODE_A};
    YudiPlClient client;
    YudiPlPath path = {21, 512, NODE_A};
    YudiPlRequest request = {1, 120000, 781250, 1};
    YudiPlAggregate aggregate;
    char name[16];

    assert(yudi_pl_init(l) == 0);
    assert(yudi_pl_add_node(l, NODE_A, 4, 16, YUDI_PL_FLOOR_EXPLICIT_ZERO) == 0);
    assert(yudi_pl_bind_voter(l, 0) == 0);
    for (unsigned i = 0; i < 17u; ++i) {
        snprintf(name, sizeof(name), "B%02u", i);
        assert(yudi_pl_add_bcm_scaled(l, name, 0x50004 + 4 * i, 1000, 4,
                                      i < 16u ? 1u : 2u, 1000, 0, 0, 0, 0,
                                      nodes, 1) == 0);
    }
    assert(yudi_pl_set_topology_complete(l, 1) == 0);
    assert(yudi_pl_bind_session(l, boot_session) == 0);
    memset(&client, 0, sizeof(client));
    client.client_id = 0;
    client.dev_name = "gpu0";
    client.tag = YUDI_PL_TAG_AMC;
    client.voter_index = 0;
    assert(yudi_pl_add_client(l, &client) == 0);
    assert(yudi_pl_request(l, 0, &path, &request) == 0);
    for (unsigned i = 0; i < l->num_nodes; ++i) {
        uint32_t sequence = l->last_evidence_sequence + 1;
        assert(sequence != 0);
        assert(yudi_pl_set_observed_floor(l, l->nodes[i].node_id, 0, 0,
                                          sequence) == 0);
        assert(yudi_pl_floor_runtime_observed(l, l->nodes[i].node_id, 1) == 0);
    }
    assert(yudi_pl_set_census(l, 1, 1) == 0);
    assert(yudi_pl_recompute(l, &aggregate) == 0);
    assert(aggregate.recompute_generation == 1);
}

static YudiIccTxnEvidence ledger_evidence(const YudiProviderLedger *l)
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

/* The owning platform supplies RSC/session evidence; the backend never does. */
static void platform_proof(YudiProviderLedger *l, YudiPlPlatformEvidence *proof)
{
    memset(proof, 0, sizeof(*proof));
    memcpy(proof->boot_session, boot_session, sizeof(boot_session));
    proof->read_sequence = l->last_evidence_sequence + 1;
    proof->rsc_generation = 77u;
    proof->rsc_generation_valid = 1;
    proof->ownership_current = 1;
    proof->unified_lock_held = 1;
    proof->cross_voter_order_valid = 1;
    proof->freshness = YUDI_PL_FRESH_CURRENT;
}

static void test_commit_core_unarmed_is_rejected(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    YudiIccTxnEvidence evidence;
    Fixture f;

    assert(l != NULL);
    ledger_fixture(l);
    evidence = ledger_evidence(l);
    platform_proof(l, &proof);
    fixture_init(&f, SIM_NORMAL, 0);
    assert(yudi_icc_commit_run(l, &evidence, &f.transport, &proof, 0, 1u,
                               SIM_TCS_ID, NULL, &result) != YUDI_ICC_COMMIT_OK);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_REJECTED);
    assert(result.safe_reject == 1u);
    assert(result.retained == 0u && result.hardware_retained == 0u);
    assert(result.transport_calls == 1u);
    assert(result.submission == YUDI_ICC_SUBMISSION_NOT_SUBMITTED);
    assert(f.sim.reads == 0u && f.sim.writes == 0u);
    assert(l->synced_generation == 0u);
    assert(yudi_iccr_poisoned(&f.backend) == 0u);
    free(l);
}

static void test_commit_core_armed_commits(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    YudiIccTxnEvidence evidence;
    Fixture f;

    assert(l != NULL);
    ledger_fixture(l);
    evidence = ledger_evidence(l);
    platform_proof(l, &proof);
    fixture_init(&f, SIM_NORMAL, 1);
    assert(yudi_icc_commit_run(l, &evidence, &f.transport, &proof, 0, 1u,
                               SIM_TCS_ID, NULL, &result) == YUDI_ICC_COMMIT_OK);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_COMMITTED);
    assert(result.complete == 1u && result.retained == 0u);
    assert(result.ledger_generation == 1u);
    assert(result.command_count == 3u);
    assert(f.backend.submitted_segments == 1u);
    assert(f.backend.completed_segments == 1u);
    assert(f.sim.triggers == 1u);
    assert(l->synced_generation == 1u);
    free(l);
}

/* Two payloads: the second must not be mistaken for a re-entry/refusal. */
static void test_multisegment_commit(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    YudiIccTxnEvidence evidence;
    Fixture f;

    assert(l != NULL);
    ledger_multisegment_fixture(l);
    evidence = ledger_evidence(l);
    platform_proof(l, &proof);
    fixture_init(&f, SIM_NORMAL, 1);
    assert(yudi_icc_commit_run(l, &evidence, &f.transport, &proof, 0, 1u,
                               SIM_TCS_ID, NULL, &result) == YUDI_ICC_COMMIT_OK);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_COMMITTED);
    assert(result.command_count == 17u);
    assert(result.segment_count == 2u && result.segments_done == 2u);
    assert(result.transport_calls == 2u);
    assert(result.submitted_segments == 2u);
    assert(result.succeeded_segments == 2u);
    assert(result.retained == 0u && result.hardware_retained == 0u);
    assert(result.partial_send == 0u && result.safe_reject == 0u);
    assert(result.complete == 1u);
    assert(f.backend.transport_calls == 2u);
    assert(f.backend.submitted_segments == 2u);
    assert(f.backend.completed_segments == 2u);
    assert(f.sim.triggers == 2u);
    assert(l->synced_generation == 1u);
    free(l);
}

/* A timeout in the commit core keeps the ledger unsynced and retains. */
static void test_commit_core_timeout_retained(void)
{
    YudiProviderLedger *l = calloc(1, sizeof(*l));
    YudiIccCommitResult result;
    YudiPlPlatformEvidence proof;
    YudiIccTxnEvidence evidence;
    Fixture f;

    assert(l != NULL);
    ledger_fixture(l);
    evidence = ledger_evidence(l);
    platform_proof(l, &proof);
    fixture_init(&f, SIM_NEVER_COMPLETE, 1);
    assert(yudi_icc_commit_run(l, &evidence, &f.transport, &proof, 0, 1u,
                               SIM_TCS_ID, NULL, &result) ==
           YUDI_ICC_COMMIT_ERR_RETAINED);
    assert(result.status == YUDI_ICC_COMMIT_STATUS_TIMEOUT);
    assert(result.retained == 1u && result.hardware_retained == 1u);
    assert(result.complete == 0u);
    assert(result.ledger_unsynced == 1u);
    assert(l->synced_generation == 0u);
    assert(yudi_iccr_poisoned(&f.backend) == 1u);
    free(l);
}

int main(void)
{
    test_read_only_default();
    puts("PASS: read-only default refuses every RPMh segment without MMIO");
    test_authorization_gate();
    puts("PASS: authorization switch needs magic/version/size/enable/token");
    test_authorized_success();
    puts("PASS: authorized commit programs real command/ACK/cleanup registers");
    test_duplicate_commit();
    puts("PASS: duplicate submission refused and poisoned");
    test_timeout_retained();
    puts("PASS: bounded completion timeout is retained and poisoned");
    test_wrong_ack_unconfirmed();
    puts("PASS: complete bits without IRQ/idle evidence are unconfirmed");
    test_partial_completion();
    puts("PASS: issued-only/first-only completion is partial, not success");
    test_partial_write_io();
    puts("PASS: failed write mid-program is never reported as not submitted");
    test_cleanup_failure();
    puts("PASS: failed cleanup after completion is never reported as success");
    test_busy_prewrite_refusal();
    puts("PASS: busy TCS refusal is deterministic and poison-free");
    test_invalid_segments();
    puts("PASS: malformed segments refused before any register access");
    test_poison_sticky_over_init();
    puts("PASS: poison reason is sticky across init/authorize");
    test_transport_state_refusal();
    puts("PASS: retained/busy transport states are refused, never reset");
    test_commit_core_unarmed_is_rejected();
    puts("PASS: commit core over an unarmed backend performs no write");
    test_commit_core_armed_commits();
    puts("PASS: commit core over an armed backend commits once");
    test_multisegment_commit();
    puts("PASS: >16-command plan commits both payloads without reject/retain");
    test_commit_core_timeout_retained();
    puts("PASS: commit core timeout retains, never syncs the ledger");
    puts("PASS: yudi ICC RPMh commit backend host contract (offline)");
    return 0;
}
