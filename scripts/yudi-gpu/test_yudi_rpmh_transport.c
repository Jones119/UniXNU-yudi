/* Host-only tests for the RPMh/RSC TCS transport contract. No hardware,
 * no MMIO mapping and no CM3 access: the register window is a fake array. */
#include "yudi_rpmh_transport.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define FAKE_REG_BYTES 0x4000u
#define FAKE_LOG_MAX 64u

enum {
    FAKE_NORMAL = 0,
    FAKE_TIMEOUT = 1,
    FAKE_PARTIAL = 2,
    FAKE_FRESH_IRQ = 3,
    FAKE_STALE = 4,
    FAKE_FRESH_IRQ_INCOMPLETE = 5,
    FAKE_FRESH_IRQ_BUSY = 6,
    FAKE_FRESH_IRQ_COMPLETE_BUSY = 7,
    FAKE_PROGRESSED_NO_IRQ = 8,
};

typedef struct {
    uint32_t offset;
    uint32_t value;
} FakeWrite;

typedef struct {
    uint32_t regs[FAKE_REG_BYTES / 4u];
    unsigned reads, writes, barriers, delays;
    unsigned fail_read_at, fail_write_at, fail_barrier_at;
    unsigned fail_delay, fail_cleanup, sticky_control, drop_amc;
    unsigned latch_irq;
    uint64_t clock_us;

    /* Nested re-entry probe: invoke execute() during the Nth read. */
    unsigned reenter_at_read;
    YudiRpmhTransport *reenter_transport;
    const YudiRpmhTcsDesc *reenter_desc;
    const YudiRpmhRegOps *reenter_ops;
    const YudiRpmhCommand *reenter_cmd;
    unsigned reenter_called;
    int reenter_rc;
    unsigned reenter_writes_before;
    unsigned reenter_writes_after;

    uint32_t tcs_base, control_off, status_off, enable_off, wait_off;
    uint32_t irq_status_off, irq_clear_off, tcs_bit;
    uint32_t cmd_slots[YUDI_RPMH_MAX_COMMANDS];
    unsigned cmd_count;

    unsigned mode, completion_delay;
    unsigned triggered, pending, trigger_count;
    uint32_t last_wait_mask, last_enable_mask, last_irq_clear;
    FakeWrite log[FAKE_LOG_MAX];
    unsigned log_count;
} Fake;

static YudiRpmhTcsDesc make_desc(unsigned tcs)
{
    YudiRpmhTcsDesc d;
    memset(&d, 0, sizeof(d));
    d.tcs_id = tcs;
    d.tcs_bit = 1u << tcs;
    d.tcs_base = YUDI_RSC_TCS_OFFSET + tcs * YUDI_RSC_TCS_STRIDE;
    d.drv_wait_clear = YUDI_RSC_TCS_OFFSET;
    d.drv_irq_status = YUDI_RSC_TCS_OFFSET + 0x04u;
    d.drv_irq_clear = YUDI_RSC_TCS_OFFSET + YUDI_RSC_IRQ_CLEAR;
    d.clear_timeout_us = 500u;
    d.poll_interval_us = 10u;
    return d;
}

static uint32_t cmd_status_offset(const Fake *f, unsigned index)
{
    return f->tcs_base + YUDI_RSC_CMD_STATUS +
           f->cmd_slots[index] * YUDI_RSC_CMD_STRIDE;
}

static void fake_configure(Fake *f, const YudiRpmhTcsDesc *d,
                           const YudiRpmhCommand *commands, unsigned count)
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
    for (unsigned i = 0; i < count && i < YUDI_RPMH_MAX_COMMANDS; ++i)
        f->cmd_slots[i] = commands[i].slot;
    f->regs[f->status_off / 4u] = 1u; /* idle */
    f->completion_delay = 2u;
}

static void fake_reset_traffic(Fake *f)
{
    f->reads = f->writes = f->barriers = f->delays = 0;
    f->log_count = 0;
}

static int fake_read(void *cookie, uint32_t offset, uint32_t *value)
{
    Fake *f = cookie;
    ++f->reads;
    if (f->fail_read_at && f->reads == f->fail_read_at) return -1;
    if (f->reenter_transport && f->reenter_at_read &&
        f->reads == f->reenter_at_read) {
        YudiRpmhResult nested;
        ++f->reenter_called;
        f->reenter_writes_before = f->writes;
        f->reenter_rc = yudi_rpmh_transport_execute(
            f->reenter_transport, f->reenter_desc, f->reenter_ops,
            f->reenter_cmd, 2u, 100u, &nested);
        f->reenter_writes_after = f->writes;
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
    if (f->fail_write_at && f->writes == f->fail_write_at) return -1;
    if ((offset & 3u) || offset > FAKE_REG_BYTES - 4u) return -1;
    if (f->fail_cleanup && offset == f->enable_off && value == 0 &&
        f->trigger_count > 0)
        return -1;
    if (f->sticky_control && offset == f->control_off) return 0;
    /* Swallow the AMC-only control write so the AMC poll times out. */
    if (f->drop_amc && offset == f->control_off &&
        value == YUDI_RSC_TCS_AMC_ENABLE)
        return 0;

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
        if (f->mode == FAKE_FRESH_IRQ) {
            f->triggered = 0;
            f->regs[f->status_off / 4u] = 1;
            for (unsigned i = 0; i < f->cmd_count; ++i)
                f->regs[cmd_status_offset(f, i) / 4u] =
                    YUDI_RPMH_CMD_STATUS_DONE_MASK;
            f->regs[f->irq_status_off / 4u] |= f->tcs_bit;
        } else if (f->mode == FAKE_STALE) {
            f->triggered = 0;
            f->regs[f->status_off / 4u] = 1;
            for (unsigned i = 0; i < f->cmd_count; ++i)
                f->regs[cmd_status_offset(f, i) / 4u] =
                    YUDI_RPMH_CMD_STATUS_DONE_MASK;
        } else if (f->mode == FAKE_FRESH_IRQ_INCOMPLETE ||
                   f->mode == FAKE_FRESH_IRQ_BUSY ||
                   f->mode == FAKE_FRESH_IRQ_COMPLETE_BUSY) {
            f->triggered = 0;
            if (f->mode == FAKE_FRESH_IRQ_INCOMPLETE) {
                /* Fresh IRQ, TCS idle, commands not complete. */
                f->regs[f->status_off / 4u] = 1;
            } else if (f->mode == FAKE_FRESH_IRQ_BUSY) {
                /* Fresh IRQ, TCS busy, commands not complete. */
                f->regs[f->status_off / 4u] = 0;
            } else {
                /* Fresh IRQ, commands complete, but TCS still busy. */
                f->regs[f->status_off / 4u] = 0;
                for (unsigned i = 0; i < f->cmd_count; ++i)
                    f->regs[cmd_status_offset(f, i) / 4u] =
                        YUDI_RPMH_CMD_STATUS_DONE_MASK;
            }
            f->regs[f->irq_status_off / 4u] |= f->tcs_bit;
        } else if (f->mode == FAKE_TIMEOUT) {
            f->triggered = 0;
        }
    }
    return 0;
}

static int fake_barrier(void *cookie)
{
    Fake *f = cookie;
    ++f->barriers;
    if (f->fail_barrier_at && f->barriers == f->fail_barrier_at) return -1;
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
    if (f->fail_delay) return -1;
    f->clock_us += us;
    if (f->triggered && f->pending > 0) {
        --f->pending;
        if (!f->pending) {
            f->triggered = 0;
            if (f->mode == FAKE_NORMAL ||
                f->mode == FAKE_PROGRESSED_NO_IRQ) {
                f->regs[f->status_off / 4u] = 1;
                for (unsigned i = 0; i < f->cmd_count; ++i)
                    f->regs[cmd_status_offset(f, i) / 4u] =
                        YUDI_RPMH_CMD_STATUS_DONE_MASK;
                if (f->mode == FAKE_NORMAL)
                    f->regs[f->irq_status_off / 4u] |= f->tcs_bit;
            } else if (f->mode == FAKE_PARTIAL) {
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

static YudiRpmhRegOps fake_ops(Fake *f)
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

static void standard_commands(YudiRpmhCommand commands[2])
{
    commands[0] = (YudiRpmhCommand){
        0u, YUDI_RSC_MSGID_WRITE_WAIT, 0x50000u, 0x1111u, 1u
    };
    commands[1] = (YudiRpmhCommand){
        1u, YUDI_RSC_MSGID_WRITE_WAIT, 0x50004u, 0x2222u, 1u
    };
}

static void test_normal_progressed(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;
    unsigned writes_after_first;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_NORMAL;
    f.completion_delay = 2u;
    ops = fake_ops(&f);

    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_OK);
    CHECK(r.error == YUDI_RPMH_OK);
    CHECK(r.tcs_id == 1u);
    CHECK(r.command_count == 2u);
    CHECK(r.wait_mask == 3u);
    CHECK(r.enable_mask == 3u);
    CHECK(r.issued_mask == 3u);
    CHECK(r.complete_mask == 3u);
    CHECK(r.progressed == 1u);
    CHECK(r.idle_seen == 1u);
    CHECK(r.cleanup_complete == 1u);
    CHECK(r.retained == 0u);
    CHECK(r.polls == 3u);
    CHECK(r.writes == 18u);
    CHECK(f.writes == 18u);
    CHECK(f.trigger_count == 1u);
    CHECK(f.last_wait_mask == 3u);
    CHECK(f.last_enable_mask == 0u);
    CHECK(f.last_irq_clear == d.tcs_bit);
    CHECK(f.regs[f.enable_off / 4u] == 0u);
    CHECK(f.regs[f.control_off / 4u] == YUDI_RSC_TCS_AMC_ENABLE);
    CHECK(f.regs[(f.irq_status_off) / 4u] == 0u);

    /* The descriptor selected TCS1 and both command slots, not a built-in map. */
    CHECK(f.regs[(d.tcs_base + YUDI_RSC_CMD_MSGID) / 4u] ==
          YUDI_RSC_MSGID_WRITE_WAIT);
    CHECK(f.regs[(d.tcs_base + YUDI_RSC_CMD_ADDR) / 4u] == 0x50000u);
    CHECK(f.regs[(d.tcs_base + YUDI_RSC_CMD_DATA) / 4u] == 0x1111u);
    CHECK(f.regs[(d.tcs_base + YUDI_RSC_CMD_STRIDE + YUDI_RSC_CMD_ADDR) / 4u] ==
          0x50004u);
    CHECK(f.regs[(d.tcs_base + YUDI_RSC_CMD_STRIDE + YUDI_RSC_CMD_DATA) / 4u] ==
          0x2222u);
    CHECK(f.regs[(d.tcs_base + YUDI_RSC_WAIT_COMPLETE) / 4u] == 3u);

    writes_after_first = f.writes;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_ERR_REENTRY);
    CHECK(r.error == YUDI_RPMH_ERR_REENTRY);
    CHECK(f.writes == writes_after_first);
    /* A cleanly completed instance may be initialized for a later batch. */
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
}

static void test_fresh_irq_and_slot_geometry(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(2u);
    YudiRpmhCommand command = {
        7u, YUDI_RSC_MSGID_WRITE_WAIT, 0x50058u, 0x3333u, 0u
    };
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    fake_configure(&f, &d, &command, 1u);
    f.mode = FAKE_FRESH_IRQ;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, &command, 1u,
                                      1000u, &r) == YUDI_RPMH_OK);
    CHECK(r.progressed == 0u);
    CHECK(r.idle_seen == 1u);
    CHECK(r.polls == 1u);
    CHECK(r.wait_mask == 0u);
    CHECK(r.enable_mask == (1u << 7));
    CHECK(r.issued_mask == (1u << 7));
    CHECK(r.complete_mask == (1u << 7));
    CHECK(r.retained == 0u);
    CHECK(f.regs[(d.tcs_base + 7u * YUDI_RSC_CMD_STRIDE +
                  YUDI_RSC_CMD_ADDR) / 4u] == 0x50058u);
    CHECK(f.regs[(d.tcs_base + 7u * YUDI_RSC_CMD_STRIDE +
                  YUDI_RSC_CMD_DATA) / 4u] == 0x3333u);
}

static void test_timeout_retained(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;
    unsigned writes_after_failure;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_TIMEOUT;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TIMEOUT);
    CHECK(r.error == YUDI_RPMH_ERR_TIMEOUT);
    CHECK(r.retained == 1u);
    CHECK(r.progressed == 1u);
    CHECK(r.issued_mask == 0u);
    CHECK(r.complete_mask == 0u);
    CHECK(r.cleanup_complete == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
    /* Failed transactions leave their programmed registers in place. */
    CHECK(f.regs[f.enable_off / 4u] == 3u);
    CHECK(f.regs[f.control_off / 4u] ==
          (YUDI_RSC_TCS_AMC_ENABLE | YUDI_RSC_TCS_TRIGGER));
    writes_after_failure = f.writes;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_RETAINED);
    CHECK(r.error == YUDI_RPMH_ERR_RETAINED);
    CHECK(f.writes == writes_after_failure);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_ERR_RETAINED);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
}

static void test_partial_retained(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_PARTIAL;
    f.completion_delay = 1u;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_PARTIAL);
    CHECK(r.error == YUDI_RPMH_ERR_PARTIAL);
    CHECK(r.retained == 1u);
    CHECK(r.issued_mask == 1u);
    CHECK(r.complete_mask == 1u);
    CHECK(r.cleanup_complete == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_RETAINED);
}

static void test_stale_completion_unconfirmed(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_STALE;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_UNCONFIRMED);
    CHECK(r.error == YUDI_RPMH_ERR_UNCONFIRMED);
    CHECK(r.retained == 1u);
    CHECK(r.progressed == 0u);
    CHECK(r.idle_seen == 1u);
    CHECK(r.complete_mask == 3u);
    CHECK(r.cleanup_complete == 0u);
}

static void test_wrong_tcs_and_busy(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d;
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    d = make_desc(2u);
    d.tcs_bit = 1u << 1; /* descriptor disagrees with its own slot */
    fake_configure(&f, &d, commands, 2u);
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS);
    CHECK(r.retained == 0u);
    CHECK(f.reads == 0u && f.writes == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_IDLE);

    d = make_desc(2u);
    d.tcs_id = 32u;
    d.tcs_bit = 1u;
    fake_configure(&f, &d, commands, 2u);
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS);
    CHECK(f.reads == 0u && f.writes == 0u);

    /* A busy TCS is refused before any write and is not retained. */
    d = make_desc(1u);
    fake_configure(&f, &d, commands, 2u);
    f.regs[f.status_off / 4u] = 0u; /* busy */
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS_BUSY);
    CHECK(r.error == YUDI_RPMH_ERR_TCS_BUSY);
    CHECK(r.retained == 0u);
    CHECK(f.writes == 0u);
    CHECK(f.reads == 1u);
    CHECK(t.state == YUDI_RPMH_STATE_IDLE);

    /* Once the pre-write condition is fixed the same instance can run. */
    f.regs[f.status_off / 4u] = 1u;
    fake_reset_traffic(&f);
    f.mode = FAKE_NORMAL;
    f.completion_delay = 2u;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_OK);
    CHECK(r.retained == 0u);
}

static void test_invalid_arguments(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    ops = fake_ops(&f);

    CHECK(yudi_rpmh_transport_execute(NULL, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, NULL) == YUDI_RPMH_ERR_INPUT);

    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, NULL, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    CHECK(yudi_rpmh_transport_execute(&t, &d, NULL, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, NULL, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 0u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 17u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      0u, &r) == YUDI_RPMH_ERR_INPUT);

    YudiRpmhRegOps broken = ops;
    broken.read32 = NULL;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &broken, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    broken = ops; broken.write32 = NULL;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &broken, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    broken = ops; broken.barrier = NULL;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &broken, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    broken = ops; broken.now_us = NULL;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &broken, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    broken = ops; broken.delay_us = NULL;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &broken, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);

    YudiRpmhCommand bad[2];
    standard_commands(bad);
    bad[0].slot = 16u;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, bad, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    standard_commands(bad);
    bad[1].slot = 0u;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, bad, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    standard_commands(bad); bad[0].msgid = 0u;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, bad, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    standard_commands(bad); bad[0].address = 0u;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, bad, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    standard_commands(bad); bad[0].wait_complete = 2u;
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, bad, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);

    YudiRpmhTcsDesc bd = d;
    bd.clear_timeout_us = 0u;
    CHECK(yudi_rpmh_transport_execute(&t, &bd, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    bd = d; bd.poll_interval_us = 0u;
    CHECK(yudi_rpmh_transport_execute(&t, &bd, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_INPUT);
    bd = d; bd.tcs_base += 1u;
    CHECK(yudi_rpmh_transport_execute(&t, &bd, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS);
    bd = d; bd.drv_wait_clear += 2u;
    CHECK(yudi_rpmh_transport_execute(&t, &bd, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS);
    bd = d; bd.tcs_base = 0xffffff00u;
    CHECK(yudi_rpmh_transport_execute(&t, &bd, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS);
    bd = d; bd.drv_irq_clear = 0xfffffffdu;
    CHECK(yudi_rpmh_transport_execute(&t, &bd, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_TCS);

    CHECK(f.reads == 0u && f.writes == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_IDLE);

    memset(&t, 0, sizeof(t));
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_STATE);
    CHECK(yudi_rpmh_transport_init(NULL) == YUDI_RPMH_ERR_INPUT);
}

static void test_io_and_cleanup_retained(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);

    /* Preflight read failure happened before any write: not retained. */
    fake_configure(&f, &d, commands, 2u);
    f.fail_read_at = 1u;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_IO);
    CHECK(r.retained == 0u);
    CHECK(f.writes == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_IDLE);
    f.fail_read_at = 0u;
    f.mode = FAKE_NORMAL;
    f.completion_delay = 2u;
    fake_reset_traffic(&f);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_OK);

    /* A write callback failure is conservatively retained. */
    fake_configure(&f, &d, commands, 2u);
    f.fail_write_at = 1u;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_IO);
    CHECK(r.retained == 1u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_RETAINED);

    /* A barrier failure after a store is also retained. */
    fake_configure(&f, &d, commands, 2u);
    f.fail_barrier_at = 1u;
    ops = fake_ops(&f);
    memset(&t, 0, sizeof(t));
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_IO);
    CHECK(r.retained == 1u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);

    /* A bounded pre-clear timeout after a write is retained. */
    fake_configure(&f, &d, commands, 2u);
    f.sticky_control = 1u;
    f.regs[f.control_off / 4u] = YUDI_RSC_TCS_TRIGGER;
    ops = fake_ops(&f);
    memset(&t, 0, sizeof(t));
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_CLEAR_TIMEOUT);
    CHECK(r.retained == 1u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);

    /* A failed local cleanup after hardware completion is retained. */
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_NORMAL;
    f.completion_delay = 2u;
    f.fail_cleanup = 1u;
    ops = fake_ops(&f);
    memset(&t, 0, sizeof(t));
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_ERR_CLEANUP);
    CHECK(r.retained == 1u);
    CHECK(r.cleanup_complete == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_ERR_RETAINED);
}

/* M7: AMC poll timeout must be reported with the exact AMC_TIMEOUT code. */
static void test_amc_timeout_exact_code(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_NORMAL;
    f.completion_delay = 2u;
    f.drop_amc = 1u;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_ERR_AMC_TIMEOUT);
    CHECK(r.error == YUDI_RPMH_ERR_AMC_TIMEOUT);
    CHECK(r.retained == 1u);
    CHECK(r.cleanup_complete == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
    /* The AMC poll failed before trigger was ever written. */
    CHECK(f.trigger_count == 0u);
    CHECK(f.regs[f.control_off / 4u] == 0u);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_ERR_RETAINED);
}

/* M10: a fresh IRQ without ISSUED|COMPL + idle/progressed must never pass. */
static void test_fresh_irq_without_completion_fails(void)
{
    static const unsigned modes[] = {
        FAKE_FRESH_IRQ_INCOMPLETE,
        FAKE_FRESH_IRQ_BUSY,
        FAKE_FRESH_IRQ_COMPLETE_BUSY,
    };
    static const int expected[] = {
        YUDI_RPMH_ERR_TIMEOUT,
        YUDI_RPMH_ERR_TIMEOUT,
        YUDI_RPMH_ERR_PARTIAL,
    };

    for (unsigned c = 0; c < sizeof(modes) / sizeof(modes[0]); ++c) {
        YudiRpmhTransport t = {0};
        YudiRpmhTcsDesc d = make_desc(1u);
        YudiRpmhCommand commands[2];
        YudiRpmhResult r;
        Fake f;
        YudiRpmhRegOps ops;

        standard_commands(commands);
        fake_configure(&f, &d, commands, 2u);
        f.mode = modes[c];
        ops = fake_ops(&f);
        CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
        CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                          100u, &r) == expected[c]);
        CHECK(r.error == expected[c]);
        CHECK(r.retained == 1u);
        CHECK(r.cleanup_complete == 0u);
        CHECK(r.progressed == 1u);
        CHECK(f.trigger_count == 1u);
        CHECK((f.regs[f.irq_status_off / 4u] & d.tcs_bit) != 0u);
        CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
        if (modes[c] == FAKE_FRESH_IRQ_INCOMPLETE) {
            CHECK(r.idle_seen == 1u);
            CHECK(r.issued_mask == 0u && r.complete_mask == 0u);
        } else if (modes[c] == FAKE_FRESH_IRQ_BUSY) {
            CHECK(r.idle_seen == 0u);
            CHECK(r.issued_mask == 0u && r.complete_mask == 0u);
        } else {
            CHECK(r.idle_seen == 0u);
            CHECK(r.issued_mask == 3u && r.complete_mask == 3u);
        }
    }
}

/* M10 success path: issued|compl completion with idle and progressed evidence
 * must pass even when no fresh IRQ bit is latched. */
static void test_progressed_without_fresh_irq_succeeds(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_PROGRESSED_NO_IRQ;
    f.completion_delay = 2u;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_OK);
    CHECK(r.error == YUDI_RPMH_OK);
    CHECK(r.issued_mask == 3u);
    CHECK(r.complete_mask == 3u);
    CHECK(r.progressed == 1u);
    CHECK(r.idle_seen == 1u);
    CHECK(r.last_irq_status == 0u);
    CHECK(r.retained == 0u);
    CHECK(r.cleanup_complete == 1u);
    CHECK(r.polls == 3u);
    CHECK(f.trigger_count == 1u);
    CHECK(f.regs[f.irq_status_off / 4u] == 0u);
    CHECK(t.state == YUDI_RPMH_STATE_DONE);
}

/* Delayed IRQ clear: a prior completion leaves the latched IRQ bit set until
 * the next transfer's pre-clear. The stale bit must be cleared before trigger
 * and must never satisfy this transfer's fresh-IRQ completion evidence. */
static void test_delayed_irq_clear_not_fresh(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.latch_irq = 1u;
    f.mode = FAKE_STALE;
    /* Prior completed transaction left its IRQ bit latched. */
    f.regs[f.irq_status_off / 4u] = d.tcs_bit;
    ops = fake_ops(&f);
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      100u, &r) == YUDI_RPMH_ERR_UNCONFIRMED);
    CHECK(r.error == YUDI_RPMH_ERR_UNCONFIRMED);
    CHECK(r.retained == 1u);
    CHECK(r.progressed == 0u);
    CHECK(r.idle_seen == 1u);
    CHECK(r.complete_mask == 3u);
    CHECK(r.last_irq_status == 0u);
    CHECK(f.trigger_count == 1u);
    CHECK((f.regs[f.irq_status_off / 4u] & d.tcs_bit) == 0u);
    CHECK(f.last_irq_clear == d.tcs_bit);
    CHECK(t.state == YUDI_RPMH_STATE_RETAINED);
}

/* Serialization: nested execute during an in-progress transaction is refused
 * before any register access; the outer call still completes normally. */
static void test_nested_reentry_rejected(void)
{
    YudiRpmhTransport t = {0};
    YudiRpmhTcsDesc d = make_desc(1u);
    YudiRpmhCommand commands[2];
    YudiRpmhResult r;
    Fake f;
    YudiRpmhRegOps ops;

    standard_commands(commands);
    fake_configure(&f, &d, commands, 2u);
    f.mode = FAKE_NORMAL;
    f.completion_delay = 2u;
    ops = fake_ops(&f);
    f.reenter_transport = &t;
    f.reenter_desc = &d;
    f.reenter_ops = &ops;
    f.reenter_cmd = commands;
    f.reenter_at_read = 3u;
    CHECK(yudi_rpmh_transport_init(&t) == YUDI_RPMH_OK);
    CHECK(yudi_rpmh_transport_execute(&t, &d, &ops, commands, 2u,
                                      1000u, &r) == YUDI_RPMH_OK);
    CHECK(f.reenter_called == 1u);
    CHECK(f.reenter_rc == YUDI_RPMH_ERR_REENTRY);
    CHECK(f.reenter_writes_after == f.reenter_writes_before);
    CHECK(f.trigger_count == 1u);
    CHECK(r.retained == 0u);
}

int main(void)
{
    test_normal_progressed();
    test_fresh_irq_and_slot_geometry();
    test_timeout_retained();
    test_partial_retained();
    test_stale_completion_unconfirmed();
    test_wrong_tcs_and_busy();
    test_invalid_arguments();
    test_io_and_cleanup_retained();
    test_amc_timeout_exact_code();
    test_fresh_irq_without_completion_fails();
    test_progressed_without_fresh_irq_succeeds();
    test_delayed_irq_clear_not_fresh();
    test_nested_reentry_rejected();
    puts("PASS: yudi RPMh host transport contract and retained negative cases");
    return 0;
}
