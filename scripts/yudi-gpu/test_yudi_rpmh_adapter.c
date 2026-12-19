/* Host-only tests for the offline RPMh/ICC adapter. No hardware, no mapping,
 * no real MMIO backend and no CM3 access: registers live in a fake array. */
#include "yudi_rpmh_adapter.h"
#include "yudi_rpmh_adapter_test.h"

#include "yudi_cmd_db.h"
#include "yudi_icc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define FAKE_REG_BYTES 0x4000u
#define FAKE_LOG_MAX 96u
#define DB_SIZE 1024u

enum {
    MODE_NORMAL = 0,
    MODE_TIMEOUT = 1,
    MODE_PARTIAL = 2,
    MODE_STALE = 3,
    MODE_FRESH_IRQ_INCOMPLETE = 4,
    MODE_BUSY_TCS = 5,
};

typedef struct {
    uint32_t offset;
    uint32_t value;
} FakeWrite;

typedef struct {
    uint32_t regs[FAKE_REG_BYTES / 4u];
    unsigned reads, writes, barriers, delays;
    uint64_t clock_us;
    unsigned fail_cleanup;
    unsigned latch_irq;
    unsigned mode, completion_delay;
    unsigned triggered, pending, trigger_count;
    uint32_t last_wait_mask, last_enable_mask, last_irq_clear;

    unsigned reenter_at_read;
    YudiRpmhAdapter *reenter_adapter;
    const YudiRpmhPlatformData *reenter_platform;
    const YudiRpmhAdapterOps *reenter_ops;
    const YudiRpmhBcmVoteSpec *reenter_votes;
    unsigned reenter_vote_count;
    unsigned reenter_triggered;
    int reenter_rc;

    uint32_t tcs_base, control_off, status_off, enable_off, wait_off;
    uint32_t irq_status_off, irq_clear_off, tcs_bit;
    uint32_t cmd_slots[YUDI_RPMH_MAX_COMMANDS];
    unsigned cmd_count;
    FakeWrite log[FAKE_LOG_MAX];
    unsigned log_count;
} Fake;

/* Synthetic caller platform data: no real yudi/diting addresses are used. */
static const YudiRpmhTcsPlatform k_platform_tcs = {
    .rsc_base = 0x100u,
    .tcs_offset = 0x200u,
    .tcs_stride = 0x100u,
    .tcs_id = 2u,
    .drv_wait_clear = 0x300u,
    .drv_irq_status = 0x304u,
    .drv_irq_clear = 0x308u,
    .clear_timeout_us = 200u,
    .poll_interval_us = 10u,
};

static const YudiRpmhBcmVoteSpec k_votes[2] = {
    {
        .name = "SH0",
        .slot = 0u,
        .address_delta = 0x10u,
        .channels = 4u,
        .buswidth = 16u,
        .enable_mask = 0u,
        .avg_kbps = 100000u,
        .peak_kbps = 200000u,
        .wait_complete = 1u,
    },
    {
        .name = "MC0",
        .slot = 7u,
        .address_delta = 0x20u,
        .channels = 4u,
        .buswidth = 4u,
        .enable_mask = 8u,
        .avg_kbps = 10000u,
        .peak_kbps = 10000u,
        .wait_complete = 0u,
    },
};

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static unsigned make_cmd_db(uint8_t db[DB_SIZE], unsigned kind)
{
    memset(db, 0, DB_SIZE);
    put32(db + 0, 0x00010000u);
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;
    if (kind == 1) db[4] = 0; /* bad magic */

    /* BCM slave header at index 0: table at 144, aux at 384. */
    put16(db + 8 + 0, YUDI_CMD_DB_BCM);
    put16(db + 8 + 2, 0u);
    put16(db + 8 + 4, 240u);
    put16(db + 8 + 6, 2u);
    put16(db + 8 + 8, 0x0100u);

    uint8_t *e0 = db + 144;
    memcpy(e0, "SH0", 3);
    put32(e0 + 16, 0x00050010u);
    put16(e0 + 20, 8u);
    put16(e0 + 22, 0u);
    if (kind == 2) put16(e0 + 20, 4u); /* malformed aux length */
    if (kind == 4) { /* non-BCM resource */
        uint8_t *h = db + 8;
        put16(h + 0, YUDI_CMD_DB_ARC);
        put16(h + 6, 1u);
    }

    uint8_t *e1 = db + 168;
    memcpy(e1, "MC0", 3);
    put32(e1 + 16, 0x00050020u);
    put16(e1 + 20, 8u);
    put16(e1 + 22, 8u);

    /* Each BCM aux: unit (4), width (2), vcd (2), little-endian. */
    put32(db + 384 + 0, 12345u);
    put16(db + 384 + 4, 16u);
    put16(db + 384 + 6, 2u);
    put32(db + 384 + 8, 12345u);
    put16(db + 384 + 12, 16u);
    put16(db + 384 + 14, 1u);
    if (kind == 3) put16(db + 384 + 4, 0u); /* malformed zero width raw */
    return DB_SIZE;
}

static void fake_configure(Fake *f, const YudiRpmhTcsDesc *d,
                           const YudiRpmhBcmVoteSpec *votes, unsigned count)
{
    memset(f, 0, sizeof(*f));
    f->tcs_base = d->tcs_base;
    f->control_off = d->tcs_base + YUDI_RSC_CONTROL;
    f->status_off = d->tcs_base + YUDI_RSC_STATUS;
    f->enable_off = d->tcs_base + YUDI_RSC_CMD_ENABLE;
    f->wait_off = d->tcs_base + YUDI_RSC_WAIT_COMPLETE;
    f->irq_status_off = d->drv_irq_status;
    f->irq_clear_off = d->drv_irq_clear;
    f->tcs_bit = d->tcs_bit;
    f->cmd_count = count;
    for (unsigned i = 0; i < count; ++i)
        f->cmd_slots[i] = votes[i].slot;
    f->regs[f->status_off / 4u] = 1u; /* idle */
    f->completion_delay = 2u;
}

static uint32_t cmd_status_offset(const Fake *f, unsigned index)
{
    return f->tcs_base + YUDI_RSC_CMD_STATUS +
           f->cmd_slots[index] * YUDI_RSC_CMD_STRIDE;
}

static int fake_read(void *cookie, uint32_t offset, uint32_t *value)
{
    Fake *f = cookie;
    ++f->reads;
    if (f->reenter_adapter && f->reenter_at_read &&
        f->reads == f->reenter_at_read) {
        YudiRpmhAdapterResult nested;
        ++f->reenter_triggered;
        f->reenter_rc = yudi_rpmh_adapter_execute(
            f->reenter_adapter, f->reenter_platform, f->reenter_ops,
            f->reenter_votes, f->reenter_vote_count, 100u, &nested);
    }
    if (!value || (offset & 3u) || offset > FAKE_REG_BYTES - 4u) return -1;
    *value = f->regs[offset / 4u];
    return 0;
}

static int fake_write(void *cookie, uint32_t offset, uint32_t value)
{
    Fake *f = cookie;
    ++f->writes;
    if (f->log_count < FAKE_LOG_MAX) {
        f->log[f->log_count].offset = offset;
        f->log[f->log_count].value = value;
        ++f->log_count;
    }
    if ((offset & 3u) || offset > FAKE_REG_BYTES - 4u) return -1;
    if (f->fail_cleanup && offset == f->enable_off && value == 0 &&
        f->trigger_count > 0)
        return -1;
    f->regs[offset / 4u] = value;
    if (offset == f->wait_off) f->last_wait_mask = value;
    if (offset == f->enable_off) f->last_enable_mask = value;
    if (offset == f->irq_clear_off) {
        f->last_irq_clear = value;
        f->regs[f->irq_status_off / 4u] &= ~value;
    }
    if (offset == f->control_off && (value & YUDI_RSC_TCS_TRIGGER)) {
        ++f->trigger_count;
        f->regs[f->status_off / 4u] = 0; /* busy */
        for (unsigned i = 0; i < f->cmd_count; ++i)
            f->regs[cmd_status_offset(f, i) / 4u] = 0;
        if (!f->latch_irq)
            f->regs[f->irq_status_off / 4u] &= ~f->tcs_bit;
        f->pending = f->completion_delay;
        f->triggered = 1;
        if (f->mode == MODE_TIMEOUT) {
            f->triggered = 0;
        } else if (f->mode == MODE_STALE) {
            f->triggered = 0;
            f->regs[f->status_off / 4u] = 1;
            for (unsigned i = 0; i < f->cmd_count; ++i)
                f->regs[cmd_status_offset(f, i) / 4u] =
                    YUDI_RPMH_CMD_STATUS_DONE_MASK;
        } else if (f->mode == MODE_FRESH_IRQ_INCOMPLETE) {
            f->triggered = 0;
            f->regs[f->status_off / 4u] = 1;
            f->regs[f->irq_status_off / 4u] |= f->tcs_bit;
        }
    }
    return 0;
}

static int fake_barrier(void *cookie)
{
    Fake *f = cookie;
    ++f->barriers;
    return 0;
}

static int fake_now(void *cookie, uint64_t *now)
{
    Fake *f = cookie;
    if (!now) return -1;
    *now = f->clock_us;
    return 0;
}

static int fake_delay(void *cookie, uint32_t us)
{
    Fake *f = cookie;
    ++f->delays;
    f->clock_us += us;
    if (f->triggered && f->pending > 0) {
        --f->pending;
        if (!f->pending) {
            f->triggered = 0;
            if (f->mode == MODE_NORMAL) {
                f->regs[f->status_off / 4u] = 1;
                for (unsigned i = 0; i < f->cmd_count; ++i)
                    f->regs[cmd_status_offset(f, i) / 4u] =
                        YUDI_RPMH_CMD_STATUS_DONE_MASK;
                f->regs[f->irq_status_off / 4u] |= f->tcs_bit;
            } else if (f->mode == MODE_PARTIAL) {
                f->regs[f->status_off / 4u] = 1;
                if (f->cmd_count)
                    f->regs[cmd_status_offset(f, 0) / 4u] =
                        YUDI_RPMH_CMD_STATUS_DONE_MASK;
                f->regs[f->irq_status_off / 4u] |= f->tcs_bit;
            }
        }
    }
    return 0;
}

static YudiRpmhRegOps fake_reg_ops(Fake *f)
{
    YudiRpmhRegOps ops;
    ops.ctx = f;
    ops.read32 = fake_read;
    ops.write32 = fake_write;
    ops.barrier = fake_barrier;
    ops.now_us = fake_now;
    ops.delay_us = fake_delay;
    return ops;
}

typedef struct {
    YudiRpmhAdapter adapter;
    YudiRpmhRegOps regs;
    YudiRpmhAdapterOps ops;
    YudiRpmhPlatformData platform;
    uint8_t db[DB_SIZE];
    YudiRpmhAdapterResult result;
} Ctx;

static void setup_ctx(Ctx *c, unsigned db_kind)
{
    YudiRpmhTcsDesc desc;
    make_cmd_db(c->db, db_kind);
    memset(&c->platform, 0, sizeof(c->platform));
    c->platform.cmd_db_bytes = c->db;
    c->platform.cmd_db_bytes_len = sizeof(c->db);
    c->platform.tcs = k_platform_tcs;
    CHECK(yudi_rpmh_adapter_derive_tcs(&c->platform.tcs, &desc) ==
          YUDI_RPMH_ADAPTER_OK);
    memset(&c->regs, 0, sizeof(c->regs));
    memset(&c->ops, 0, sizeof(c->ops));
    c->ops.struct_version = YUDI_RPMH_ADAPTER_VERSION;
    c->ops.struct_size = sizeof(c->ops);
    c->ops.backend = YUDI_RPMH_BACKEND_TEST_OPS;
    memset(&c->adapter, 0, sizeof(c->adapter));
    CHECK(yudi_rpmh_adapter_init(&c->adapter) == YUDI_RPMH_ADAPTER_OK);
}

static void bind_fake(Ctx *c, Fake *f)
{
    YudiRpmhTcsDesc desc;
    CHECK(yudi_rpmh_adapter_derive_tcs(&c->platform.tcs, &desc) ==
          YUDI_RPMH_ADAPTER_OK);
    fake_configure(f, &desc, k_votes, 2u);
    c->regs = fake_reg_ops(f);
    c->ops.reg_ops = &c->regs;
}

static void test_derive_tcs_from_platform(void)
{
    YudiRpmhTcsDesc d;
    YudiRpmhTcsPlatform p = k_platform_tcs;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) == YUDI_RPMH_ADAPTER_OK);
    CHECK(d.tcs_id == 2u && d.tcs_bit == 4u);
    CHECK(d.tcs_base == 0x100u + 0x200u + 2u * 0x100u);
    CHECK(d.drv_wait_clear == 0x300u && d.drv_irq_status == 0x304u &&
          d.drv_irq_clear == 0x308u);
    CHECK(yudi_rpmh_adapter_derive_tcs(NULL, &d) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    p.tcs_id = 32u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) ==
          YUDI_RPMH_ADAPTER_ERR_TCS);
    p = k_platform_tcs;
    p.tcs_stride = 0u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) ==
          YUDI_RPMH_ADAPTER_ERR_TCS);
    p = k_platform_tcs;
    p.tcs_stride = 3u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) ==
          YUDI_RPMH_ADAPTER_ERR_TCS);
    p = k_platform_tcs;
    p.rsc_base = 0xfffffff0u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) ==
          YUDI_RPMH_ADAPTER_ERR_TCS);
    p = k_platform_tcs;
    p.drv_irq_clear = 0x302u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) ==
          YUDI_RPMH_ADAPTER_ERR_TCS);
    p = k_platform_tcs;
    p.poll_interval_us = 0u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);

    /* Different caller-selected geometry produces a different descriptor. */
    p = k_platform_tcs;
    p.tcs_id = 5u;
    p.tcs_offset = 0x80u;
    p.tcs_stride = 0x200u;
    CHECK(yudi_rpmh_adapter_derive_tcs(&p, &d) == YUDI_RPMH_ADAPTER_OK);
    CHECK(d.tcs_id == 5u && d.tcs_bit == 32u);
    CHECK(d.tcs_base == 0x100u + 0x80u + 5u * 0x200u);
}

static void test_vote_encoding_boundaries(void)
{
    uint32_t data = 0;
    CHECK(yudi_rpmh_bcm_vote_encode(100000u, 200000u, 12345u, 16u,
                                    4u, 16u, 0u, 1, 1, &data) ==
          YUDI_RPMH_ADAPTER_OK);
    CHECK(data == (YUDI_ICC_BCM_COMMIT | YUDI_ICC_BCM_VALID |
                   ((uint32_t)2025u << 14) | 16200u));
    /* ACV-style enable mask replaces nonzero Y and zeroes X. */
    CHECK(yudi_rpmh_bcm_vote_encode(10000u, 10000u, 12345u, 16u,
                                    4u, 4u, 8u, 1, 1, &data) ==
          YUDI_RPMH_ADAPTER_OK);
    CHECK((data & YUDI_ICC_BCM_VOTE_MASK) == 8u);
    CHECK(((data >> 14) & YUDI_ICC_BCM_VOTE_MASK) == 0u);
    CHECK((data & YUDI_ICC_BCM_VALID) != 0u);
    /* Exact mask boundary is accepted; one over is rejected, never clamped. */
    CHECK(yudi_rpmh_bcm_vote_encode(0xffffffffu, 1u, 1u, 1u, 1u, 1u,
                                    0u, 1, 1, &data) ==
          YUDI_RPMH_ADAPTER_ERR_VOTE);
    CHECK(yudi_rpmh_bcm_vote_encode(1000u, 1000u, 1u, 1u, 1u, 1u,
                                    0x4000u, 1, 1, &data) ==
          YUDI_RPMH_ADAPTER_ERR_VOTE);
    CHECK(yudi_rpmh_bcm_vote_encode(1000u, 1000u, 0u, 1u, 1u, 1u,
                                    0u, 1, 1, &data) ==
          YUDI_RPMH_ADAPTER_ERR_VOTE);
    CHECK(yudi_rpmh_bcm_vote_encode(1000u, 1000u, 1u, 0u, 1u, 1u,
                                    0u, 1, 1, &data) ==
          YUDI_RPMH_ADAPTER_ERR_VOTE);
    CHECK(yudi_rpmh_bcm_vote_encode(1000u, 1000u, 1u, 1u, 1u, 1u,
                                    0u, 1, 1, NULL) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
}

static void test_complete_and_descriptor_used(void)
{
    Ctx c;
    Fake f;
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_NORMAL;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 1000u, &c.result) ==
          YUDI_RPMH_OK);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_COMPLETE);
    CHECK(c.result.complete == 1u && c.result.retained == 0u &&
          c.result.timed_out == 0u && c.result.partial == 0u);
    CHECK(c.result.tcs_id == 2u && c.result.command_count == 2u);
    CHECK(c.result.adapter_rc == YUDI_RPMH_ADAPTER_OK &&
          c.result.transport_rc == YUDI_RPMH_OK);
    CHECK(f.trigger_count == 1u);
    CHECK(f.last_wait_mask == (1u << 0));
    CHECK(f.last_enable_mask == 0u);
    CHECK(f.regs[c.result.tcs_desc.tcs_base / 4u +
                 YUDI_RSC_CONTROL / 4u] == YUDI_RSC_TCS_AMC_ENABLE);
    CHECK(f.regs[(c.result.tcs_desc.tcs_base + YUDI_RSC_CMD_MSGID) / 4u] ==
          YUDI_RSC_MSGID_WRITE_WAIT);
    CHECK(f.regs[(c.result.tcs_desc.tcs_base + YUDI_RSC_CMD_ADDR) / 4u] ==
          0x50010u + 0x10u);
    CHECK(f.regs[(c.result.tcs_desc.tcs_base +
                  7u * YUDI_RSC_CMD_STRIDE + YUDI_RSC_CMD_MSGID) / 4u] ==
          YUDI_RPMH_ADAPTER_MSGID_WRITE);
    CHECK(f.regs[(c.result.tcs_desc.tcs_base +
                  7u * YUDI_RSC_CMD_STRIDE + YUDI_RSC_CMD_ADDR) / 4u] ==
          0x50020u + 0x20u);
    CHECK(f.regs[(c.result.tcs_desc.tcs_base +
                  7u * YUDI_RSC_CMD_STRIDE + YUDI_RSC_CMD_DATA) / 4u] ==
          (YUDI_ICC_BCM_COMMIT | YUDI_ICC_BCM_VALID |
           ((uint32_t)0u << 14) | 8u));
    /* Clean completion may be re-initialized for a later batch. */
    CHECK(yudi_rpmh_adapter_init(&c.adapter) == YUDI_RPMH_ADAPTER_OK);
}

static void test_timeout_partial_stale_fresh(void)
{
    Ctx c;
    Fake f;

    /* Timeout after writes: retained, later execute/init refused. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_TIMEOUT;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ERR_TIMEOUT);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_TIMEOUT);
    CHECK(c.result.timed_out == 1u && c.result.retained == 1u &&
          c.result.started == 1u);
    {
        unsigned writes = f.writes;
        CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                        k_votes, 2u, 100u, &c.result) ==
              YUDI_RPMH_ADAPTER_ERR_RETAINED);
        CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_RETAINED);
        CHECK(f.writes == writes);
        CHECK(yudi_rpmh_adapter_init(&c.adapter) ==
              YUDI_RPMH_ADAPTER_ERR_RETAINED);
    }

    /* Partial completion before timeout: partial bit + retained. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_PARTIAL;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ERR_PARTIAL);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_PARTIAL);
    CHECK(c.result.partial == 1u && c.result.timed_out == 1u &&
          c.result.retained == 1u);
    CHECK(c.result.transport.issued_mask == (1u << 0));
    CHECK(c.result.transport.complete_mask == (1u << 0));

    /* Stale completion without fresh IRQ/progress is unconfirmed. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_STALE;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ERR_UNCONFIRMED);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_UNCONFIRMED);
    CHECK(c.result.stale_or_unconfirmed == 1u && c.result.retained == 1u);

    /* Fresh IRQ with incomplete commands is never success. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_FRESH_IRQ_INCOMPLETE;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ERR_TIMEOUT);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_TIMEOUT);
    CHECK(c.result.timed_out == 1u && c.result.retained == 1u &&
          c.result.complete == 0u);
    CHECK(c.result.transport.complete_mask == 0u);
}

static void test_busy_reentry_and_cleanup(void)
{
    Ctx c;
    Fake f;

    /* TCS already busy: pre-write refusal, not retained, retry allowed. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_BUSY_TCS;
    f.regs[f.status_off / 4u] = 0u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ERR_TCS_BUSY);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_BUSY);
    CHECK(c.result.retained == 0u && c.result.started == 0u);
    CHECK(f.writes == 0u);
    f.mode = MODE_NORMAL;
    f.regs[f.status_off / 4u] = 1u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 1000u, &c.result) ==
          YUDI_RPMH_OK);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_COMPLETE);

    /* Nested execute during the transport busy window is rejected. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_NORMAL;
    f.reenter_at_read = 1u;
    f.reenter_adapter = &c.adapter;
    f.reenter_platform = &c.platform;
    f.reenter_ops = &c.ops;
    f.reenter_votes = k_votes;
    f.reenter_vote_count = 2u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 1000u, &c.result) ==
          YUDI_RPMH_OK);
    CHECK(f.reenter_triggered == 1u);
    CHECK(f.reenter_rc == YUDI_RPMH_ADAPTER_ERR_REENTRY);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_COMPLETE);

    /* Cleanup write failure after trigger is retained and diagnosed. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    f.mode = MODE_NORMAL;
    f.fail_cleanup = 1u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 1000u, &c.result) ==
          YUDI_RPMH_ERR_CLEANUP);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_CLEANUP_FAILED);
    CHECK(c.result.cleanup_failed == 1u && c.result.retained == 1u &&
          c.result.started == 1u);
    CHECK(yudi_rpmh_adapter_init(&c.adapter) ==
          YUDI_RPMH_ADAPTER_ERR_RETAINED);

    /* Invalid TCS descriptor is rejected before any transport access. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    c.platform.tcs.tcs_id = 40u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_TCS);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
    CHECK(c.result.retained == 0u && f.reads == 0u && f.writes == 0u);
}

static void test_bad_cmd_db_and_votes(void)
{
    Ctx c;
    Fake f;
    YudiRpmhBcmVoteSpec bad_votes[2];

    /* Bad cmd-db header, malformed aux/zero width, missing resource, non-BCM. */
    static const unsigned bad_kinds[] = {1u, 2u, 3u, 4u};
    for (unsigned i = 0; i < sizeof(bad_kinds) / sizeof(bad_kinds[0]); ++i) {
        setup_ctx(&c, bad_kinds[i]);
        bind_fake(&c, &f);
        CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                        k_votes, 2u, 100u, &c.result) ==
              YUDI_RPMH_ADAPTER_ERR_CMD_DB);
        CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
        CHECK(c.result.retained == 0u && f.reads == 0u && f.writes == 0u);
    }
    /* Non-BCM slave entry is rejected even when its aux/address are valid. */
    setup_ctx(&c, 4u);
    {
        Fake single;
        YudiRpmhTcsDesc desc;
        CHECK(yudi_rpmh_adapter_derive_tcs(&c.platform.tcs, &desc) ==
              YUDI_RPMH_ADAPTER_OK);
        fake_configure(&single, &desc, k_votes, 1u);
        c.regs = fake_reg_ops(&single);
        c.ops.reg_ops = &c.regs;
        CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                        k_votes, 1u, 100u, &c.result) ==
              YUDI_RPMH_ADAPTER_ERR_CMD_DB);
        CHECK(c.result.retained == 0u && single.reads == 0u &&
              single.writes == 0u);
    }

    /* Missing resource name. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    memcpy(bad_votes, k_votes, sizeof(k_votes));
    bad_votes[1].name = "NOPE";
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    bad_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_CMD_DB);
    CHECK(f.reads == 0u && f.writes == 0u);

    /* Vote overflow rejects the whole batch before any transport access. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    memcpy(bad_votes, k_votes, sizeof(k_votes));
    bad_votes[0].avg_kbps = 0xffffffffu;
    bad_votes[0].peak_kbps = 1u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    bad_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_VOTE);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
    CHECK(c.result.retained == 0u && f.reads == 0u && f.writes == 0u);

    /* Duplicate/out-of-range slots and bad wait flag are pre-write errors. */
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    memcpy(bad_votes, k_votes, sizeof(k_votes));
    bad_votes[1].slot = 0u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    bad_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    memcpy(bad_votes, k_votes, sizeof(k_votes));
    bad_votes[0].slot = YUDI_RPMH_MAX_COMMANDS;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    bad_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    memcpy(bad_votes, k_votes, sizeof(k_votes));
    bad_votes[0].wait_complete = 2u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    bad_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    CHECK(f.reads == 0u && f.writes == 0u);
}

static void test_backend_unavailable(void)
{
    Ctx c;
    Fake f;
    YudiRpmhAdapterOps none = {0};
    YudiRpmhAdapterOps real = {0};

    CHECK(yudi_rpmh_adapter_real_mmio_available() == 0u);
    CHECK(yudi_rpmh_adapter_test_backend_enabled() == 1u);
    setup_ctx(&c, 0u);
    bind_fake(&c, &f);
    none = c.ops;
    none.backend = YUDI_RPMH_BACKEND_NONE;
    none.reg_ops = &c.regs;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &none,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_BACKEND);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_BLOCKED);
    CHECK(c.result.retained == 0u && f.reads == 0u && f.writes == 0u);

    real = c.ops;
    real.backend = YUDI_RPMH_BACKEND_REAL_MMIO;
    real.reg_ops = &c.regs;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &real,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_BACKEND);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_BLOCKED);
    CHECK(f.reads == 0u && f.writes == 0u);

    /* Missing reg ops for TEST_OPS also fails without touching the backend. */
    c.ops.reg_ops = NULL;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    CHECK(f.reads == 0u && f.writes == 0u);

    /* Missing backend does not poison the adapter for a later valid host run. */
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &none,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_BACKEND);
    bind_fake(&c, &f);
    f.mode = MODE_NORMAL;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &c.ops,
                                    k_votes, 2u, 1000u, &c.result) ==
          YUDI_RPMH_OK);

    /* Explicit platform backend (XNU-supplied reg ops) executes the same
     * contract; missing reg_ops is rejected before any register access. */
    {
        Ctx p;
        Fake pf;
        setup_ctx(&p, 0u);
        bind_fake(&p, &pf);
        p.ops.backend = YUDI_RPMH_BACKEND_PLATFORM;
        p.ops.reg_ops = NULL;
        CHECK(yudi_rpmh_adapter_execute(&p.adapter, &p.platform, &p.ops,
                                        k_votes, 2u, 100u, &p.result) ==
              YUDI_RPMH_ADAPTER_ERR_INPUT);
        CHECK(pf.reads == 0u && pf.writes == 0u);
        p.ops.reg_ops = &p.regs;
        CHECK(yudi_rpmh_adapter_execute(&p.adapter, &p.platform, &p.ops,
                                        k_votes, 2u, 1000u, &p.result) ==
              YUDI_RPMH_OK);
    }
}

static void test_ops_abi_format(void)
{
    Ctx c;
    Fake f;
    YudiRpmhAdapterOps bad = {0};

    setup_ctx(&c, 0u);
    bind_fake(&c, &f);

    /* Mismatched/zero ops ABI fields are rejected before backend/tcs/cmd-db. */
    bad = c.ops;
    bad.struct_version = 0u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &bad,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
    CHECK(f.reads == 0u && f.writes == 0u);

    bad = c.ops;
    bad.struct_version = YUDI_RPMH_ADAPTER_VERSION + 1u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &bad,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
    CHECK(f.reads == 0u && f.writes == 0u);

    bad = c.ops;
    bad.struct_size = (uint32_t)sizeof(bad) - 1u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &bad,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
    CHECK(f.reads == 0u && f.writes == 0u);

    bad = c.ops;
    bad.struct_size = 0u;
    CHECK(yudi_rpmh_adapter_execute(&c.adapter, &c.platform, &bad,
                                    k_votes, 2u, 100u, &c.result) ==
          YUDI_RPMH_ADAPTER_ERR_INPUT);
    CHECK(c.result.outcome == YUDI_RPMH_OUTCOME_INVALID);
    CHECK(f.reads == 0u && f.writes == 0u);
}

int main(void)
{
    test_derive_tcs_from_platform();
    test_vote_encoding_boundaries();
    test_complete_and_descriptor_used();
    test_timeout_partial_stale_fresh();
    test_busy_reentry_and_cleanup();
    test_bad_cmd_db_and_votes();
    test_backend_unavailable();
    test_ops_abi_format();
    puts("PASS: yudi RPMh adapter host contract (offline, no real MMIO)");
    return 0;
}
