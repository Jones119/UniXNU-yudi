/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the stage40 read-only census core on a fake MMIO window. */
#include "yudi_icc_census_core.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define WINDOW_SIZE 0x4000u
#define DB_SIZE 512u
#define MAX_READ_LOG 1200u

static const uint8_t session[16] = {
    0x22, 0x74, 0x3c, 0x62, 0x49, 0x6d, 0x49, 0x57,
    0x84, 0xf7, 0x9f, 0x51, 0xa1, 0xd5, 0xb2, 0x00
};

typedef struct {
    uint32_t regs[WINDOW_SIZE / 4u];
    uint32_t read_offsets[MAX_READ_LOG];
    unsigned reads, writes;
    unsigned fail_at_read; /* 1-based; 0 disables */
    int fail_rc;
    uint32_t fail_value;
} Fake;

typedef struct {
    YudiIccCensusCoreGeometry geometry;
    YudiIccCensusCoreTcs tcs[16];
    YudiIccCensusCoreCmd cmds[256];
    unsigned geometry_count, tcs_count, cmd_count, summaries;
    char kinds[300];
    unsigned kind_count;
    uint32_t last_seq;
    YudiIccCensusCoreSummary summary;
    int have_summary;
    int fail_geometry, fail_tcs_at, fail_cmd_at, fail_summary;
} Capture;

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

static void make_cmd_db(uint8_t db[DB_SIZE], unsigned kind)
{
    memset(db, 0, DB_SIZE);
    put32(db + 0, 0x00010000u);
    db[4] = 0xdb; db[5] = 0x30; db[6] = 0x03; db[7] = 0x0c;
    if (kind == 1u) db[4] = 0u;
    put16(db + 8 + 0, 5u);
    put16(db + 8 + 2, 0u);
    put16(db + 8 + 4, 240u);
    put16(db + 8 + 6, 2u);
    put16(db + 8 + 8, 0x0100u);
    uint8_t *e0 = db + 144;
    memcpy(e0, "SH0", 3);
    put32(e0 + 16, 0x00050010u);
    put16(e0 + 20, 8u);
    put16(e0 + 22, 0u);
    uint8_t *e1 = db + 168;
    memcpy(e1, "MC0", 3);
    put32(e1 + 16, 0x00050020u);
    put16(e1 + 20, 8u);
    put16(e1 + 22, 8u);
    put32(db + 384 + 0, 12345u);
    put16(db + 384 + 4, 16u);
    put16(db + 384 + 6, 2u);
    put32(db + 384 + 8, 12345u);
    put16(db + 384 + 12, 16u);
    put16(db + 384 + 14, 1u);
}

static void make_desc(YudiRpmhPlatformDesc *d, const uint8_t *db)
{
    static const uint32_t cells[10] = {2u, 3u, 0u, 2u, 1u, 2u,
                                       3u, 0u, 4u, 1u};
    memset(d, 0, sizeof(*d));
    d->struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
    d->struct_size = (uint32_t)sizeof(*d);
    /* yudi stock apps shape: window starts at drv_window_base, drv_base=0,
     * tcs_offset=0xd00, stride=672 -> tcs_base = 0xd00 + tcs * 672. */
    d->controller_base = 0x17a00000u;
    d->drv_window_base = 0x17a20000u;
    d->window_size = WINDOW_SIZE;
    d->drv_base = 0u;
    d->tcs_offset = 0xd00u;
    d->tcs_stride = 672u;
    d->tcs_count = 8u;
    for (unsigned i = 0; i < 8; ++i) d->tcs_ids[i] = i;
    d->hw_config_offset = 0x0cu;
    d->wait_mask = 3u;
    d->cells_count = 10u;
    memcpy(d->cells, cells, sizeof(cells));
    d->rsc_domain = 0u;
    d->voter_index = 0u;
    d->drv_id = 2u;
    d->cmd_db_bytes = db;
    d->cmd_db_len = DB_SIZE;
}

static uint32_t tcs_base(unsigned id)
{
    return 0xd00u + id * 672u;
}

static int fake_read(void *ctx, uint32_t offset, uint32_t *value)
{
    Fake *f = ctx;
    ++f->reads;
    if (f->reads <= MAX_READ_LOG) f->read_offsets[f->reads - 1] = offset;
    if (f->fail_at_read == f->reads) {
        if (value) *value = f->fail_value;
        return f->fail_rc;
    }
    if (!value || (offset & 3u) || offset > WINDOW_SIZE - 4u) return -1;
    *value = f->regs[offset / 4u];
    return YUDI_RPMH_PLATFORM_READ_OK;
}

static int fake_write(void *ctx, uint32_t offset, uint32_t value)
{
    Fake *f = ctx;
    (void)offset;
    (void)value;
    ++f->writes;
    return 0;
}

static void fake_init(Fake *f, uint32_t hw_config)
{
    memset(f, 0, sizeof(*f));
    f->regs[0x0c / 4u] = hw_config;
    for (unsigned id = 0; id < 8; ++id) {
        uint32_t base = tcs_base(id);
        f->regs[(base + YUDI_RSC_CONTROL) / 4u] = 0u;
        f->regs[(base + YUDI_RSC_STATUS) / 4u] = 1u;
        f->regs[(base + YUDI_RSC_CMD_ENABLE) / 4u] = 0u;
        f->regs[(base + YUDI_RSC_WAIT_COMPLETE) / 4u] = 0u;
        for (unsigned slot = 0; slot < 16; ++slot) {
            uint32_t cmd = base + slot * YUDI_RSC_CMD_STRIDE;
            f->regs[(cmd + YUDI_RSC_CMD_MSGID) / 4u] = 0x10108u;
            f->regs[(cmd + YUDI_RSC_CMD_ADDR) / 4u] = 0x5000u + slot;
            f->regs[(cmd + YUDI_RSC_CMD_DATA) / 4u] = 0x100u + slot;
            f->regs[(cmd + YUDI_RSC_CMD_STATUS) / 4u] =
                (slot & 1u) ? 0x00010000u : 0x00010001u;
        }
    }
}

static void make_ops(YudiRpmhPlatformOps *ops, Fake *f)
{
    memset(ops, 0, sizeof(*ops));
    ops->struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
    ops->struct_size = (uint32_t)sizeof(*ops);
    ops->ctx = f;
    ops->read32 = fake_read;
    ops->write32 = fake_write;
}

static void capture_init(Capture *c)
{
    memset(c, 0, sizeof(*c));
}

static int capture_enter(Capture *c, uint32_t seq, char kind)
{
    assert(seq != 0u);
    assert(seq > c->last_seq);
    assert(c->kind_count < sizeof(c->kinds));
    c->last_seq = seq;
    c->kinds[c->kind_count++] = kind;
    return 0;
}

static int on_geometry(void *ctx, const YudiIccCensusCoreGeometry *r)
{
    Capture *c = ctx;
    if (capture_enter(c, r->seq, 'g') != 0) return -1;
    ++c->geometry_count;
    assert(c->geometry_count == 1u);
    assert(c->tcs_count == 0u && c->cmd_count == 0u && c->summaries == 0u);
    c->geometry = *r;
    if (c->fail_geometry) return -1;
    return 0;
}

static int on_tcs(void *ctx, const YudiIccCensusCoreTcs *r)
{
    Capture *c = ctx;
    if (capture_enter(c, r->seq, 't') != 0) return -1;
    assert(c->geometry_count == 1u && c->summaries == 0u);
    ++c->tcs_count;
    assert(c->tcs_count <= 16u);
    c->tcs[c->tcs_count - 1] = *r;
    if (c->fail_tcs_at && (int)c->tcs_count == c->fail_tcs_at) return -1;
    return 0;
}

static int on_cmd(void *ctx, const YudiIccCensusCoreCmd *r)
{
    Capture *c = ctx;
    if (capture_enter(c, r->seq, 'c') != 0) return -1;
    assert(c->geometry_count == 1u && c->summaries == 0u);
    ++c->cmd_count;
    assert(c->cmd_count <= 256u);
    c->cmds[c->cmd_count - 1] = *r;
    if (c->fail_cmd_at && (int)c->cmd_count == c->fail_cmd_at) return -1;
    return 0;
}

static int on_summary(void *ctx, const YudiIccCensusCoreSummary *s)
{
    Capture *c = ctx;
    if (capture_enter(c, s->seq, 's') != 0) return -1;
    assert(c->geometry_count <= 1u);
    assert(c->geometry_count == 1u || (c->tcs_count == 0u &&
                                      c->cmd_count == 0u));
    ++c->summaries;
    assert(c->summaries == 1u);
    c->summary = *s;
    c->have_summary = 1;
    if (c->fail_summary) return -1;
    return 0;
}

static void make_sink(YudiIccCensusCoreSink *sink)
{
    memset(sink, 0, sizeof(*sink));
    sink->geometry = on_geometry;
    sink->tcs = on_tcs;
    sink->cmd = on_cmd;
    sink->summary = on_summary;
}

static int offset_is_census_only(const YudiRpmhPlatformDesc *d, uint32_t off)
{
    if (off == d->hw_config_offset) return 1;
    for (unsigned i = 0; i < d->tcs_count; ++i) {
        uint32_t base = tcs_base(d->tcs_ids[i]);
        if (off == base + YUDI_RSC_CONTROL ||
            off == base + YUDI_RSC_STATUS ||
            off == base + YUDI_RSC_CMD_ENABLE ||
            off == base + YUDI_RSC_WAIT_COMPLETE)
            return 1;
        for (unsigned slot = 0; slot < 16; ++slot) {
            uint32_t cmd = base + slot * YUDI_RSC_CMD_STRIDE;
            if (off == cmd + YUDI_RSC_CMD_MSGID ||
                off == cmd + YUDI_RSC_CMD_ADDR ||
                off == cmd + YUDI_RSC_CMD_DATA ||
                off == cmd + YUDI_RSC_CMD_STATUS)
                return 1;
        }
    }
    return 0;
}

static void test_normal_read_only_stage40_evidence(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    YudiIccCensusCore core;
    YudiIccCensusCoreSink sink;
    Fake f;
    Capture cap;

    make_cmd_db(db, 0u);
    make_desc(&d, db);
    fake_init(&f, 8u << 12);
    make_ops(&ops, &f);
    capture_init(&cap);
    make_sink(&sink);
    yudi_icc_census_core_init(&core);
    core.next_sequence = 7u; /* last fixed prefix record */
    assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink, &cap) ==
           YUDI_ICC_CENSUS_CORE_OK);
    assert(f.reads == 1u + 8u * (4u + 16u * 4u));
    assert(f.writes == 0u);
    for (unsigned i = 0; i < f.reads; ++i)
        assert(offset_is_census_only(&d, f.read_offsets[i]));
    assert(cap.geometry_count == 1u && cap.tcs_count == 8u &&
           cap.cmd_count == 128u && cap.summaries == 1u);
    assert(cap.kind_count == 138u && cap.kinds[0] == 'g' &&
           cap.kinds[137] == 's');
    assert(cap.geometry.seq == 8u);
    for (unsigned i = 0; i < 8u; ++i) {
        assert(cap.kinds[1u + i * 17u] == 't');
        for (unsigned slot = 0; slot < 16u; ++slot)
            assert(cap.kinds[2u + i * 17u + slot] == 'c');
        assert(cap.tcs[i].seq == 9u + i * 17u);
        for (unsigned slot = 0; slot < 16u; ++slot)
            assert(cap.cmds[i * 16u + slot].seq ==
                   10u + i * 17u + slot);
    }
    assert(cap.last_seq == 145u);
    for (unsigned i = 0; i < cap.tcs_count; ++i) {
        assert(cap.tcs[i].tcs == i);
        assert(cap.tcs[i].control_status == YUDI_IS_READ_OK);
        assert(cap.tcs[i].status_status == YUDI_IS_READ_OK);
        assert(cap.tcs[i].enabled_status == YUDI_IS_READ_OK);
        assert(cap.tcs[i].wait_status == YUDI_IS_READ_OK);
        assert(cap.tcs[i].control == 0u && cap.tcs[i].status == 1u);
        assert(cap.tcs[i].enabled == 0u && cap.tcs[i].wait_mask == 0u);
        assert(cap.tcs[i].masks_valid == 1u);
        assert(cap.tcs[i].complete_mask == 0xffffu);
        assert(cap.tcs[i].cmd_status_ok_mask == 0x5555u);
    }
    for (unsigned i = 0; i < cap.cmd_count; ++i) {
        const YudiIccCensusCoreCmd *r = &cap.cmds[i];
        assert(r->tcs == i / 16u && r->slot == i % 16u);
        assert(r->msgid_status == YUDI_IS_READ_OK);
        assert(r->addr_status == YUDI_IS_READ_OK);
        assert(r->data_status == YUDI_IS_READ_OK);
        assert(r->cmd_status_read == YUDI_IS_READ_OK);
        assert(r->msgid == 0x10108u);
        assert(r->addr == 0x5000u + r->slot);
        assert(r->data == 0x100u + r->slot);
        assert(r->cmd_status == ((r->slot & 1u) ? 0x00010000u : 0x00010001u));
    }
    assert(cap.have_summary == 1);
    const YudiIccCensusCoreSummary *s = &cap.summary;
    assert(s->rc == 0 && s->seq == 145u);
    assert(s->tcs_records == 8u && s->cmd_records == 128u &&
           s->read_errors == 0u);
    assert(s->timeout_reads == 0u && s->partial_reads == 0u &&
           s->io_reads == 0u);
    assert(s->bound == 1u && s->write_requests_blocked == 0u &&
           s->seq_overflow == 0u);
    assert(memcmp(s->boot_session, session, 16) == 0);
    assert(s->geometry.seq == 8u);
    assert(s->geometry.controller_base == 0x17a00000u);
    assert(s->geometry.drv_window_base == 0x17a20000u);
    assert(s->geometry.window_size == WINDOW_SIZE);
    assert(s->geometry.drv_base == 0u);
    assert(s->geometry.drv_id == 2u);
    assert(s->geometry.tcs_offset == 0xd00u);
    assert(s->geometry.wait_mask == 3u);
    assert(cap.geometry.controller_base == 0x17a00000u);
    assert(cap.geometry.drv_window_base == 0x17a20000u);
    assert(cap.geometry.drv_base == 0u);
    assert(cap.geometry.tcs_offset == 0xd00u);
    assert(s->geometry.hw_config == (8u << 12));
    assert(s->geometry.hw_read_status == YUDI_IS_READ_OK);
    assert(s->geometry.hw_read_rc == 0);
    assert(s->geometry.cfg_attempted == 1u && s->geometry.cfg_rc == 0);
    assert(s->geometry.max_tcs == 8u && s->geometry.total_tcs == 8u);
    assert(s->geometry.rsc_domain == 0u && s->geometry.voter_index == 0u);
    assert(s->cmd_db_valid == 1u && s->cmd_db_rc == 0);
    assert(s->cmd_db_slaves == 1u && s->cmd_db_entries == 2u &&
           s->cmd_db_bcm_entries == 2u);
    assert(s->floor_bound == 0u);
    assert(s->unknown_writers == YUDI_ICC_CENSUS_UNKNOWN);
    assert(s->ownership == 0u && s->rsc_generation_valid == 0u &&
           s->rsc_generation == 0u);
    assert(s->unified_lock == 0u && s->cross_voter_order == 0u &&
           s->all_writers_current == 0u && s->unknown_writers_absent == 0u);
    assert(s->floor_evidence == YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    assert(s->floor_source_ready == 0u && s->commit_eligible == 0u);
    assert(s->send_allowed == 0u && s->real_ddr_commit == 0u &&
           s->absolute_commit_allowed == 0u);
    assert(s->read_only == 1u && s->display_visited == 0u &&
           s->write_operations == 0u);
}

static void test_read_failure_partial_and_timeout(void)
{
    static const int modes[3] = {
        YUDI_RPMH_PLATFORM_READ_ERR_IO,
        YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT,
        YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL,
    };
    for (unsigned m = 0; m < 3; ++m) {
        uint8_t db[DB_SIZE];
        YudiRpmhPlatformDesc d;
        YudiRpmhPlatformOps ops;
        YudiIccCensusCore core;
        YudiIccCensusCoreSink sink;
        Fake f;
        Capture cap;
        unsigned fail_read;

        make_cmd_db(db, 0u);
        make_desc(&d, db);
        fake_init(&f, 8u << 12);
        make_ops(&ops, &f);
        /* HW_CONFIG #1; TCS0 header #2..5; TCS0 cmds #6..69; TCS1 header
         * #70..73; TCS1 slots 0..2 #74..85; slot3 MSGID/ADDR/DATA #86..88. */
        fail_read = 1u + 4u + 16u * 4u + 4u + 3u * 4u + 3u;
        f.fail_at_read = fail_read;
        f.fail_rc = modes[m];
        f.fail_value = 0xdeadbeefu;
        capture_init(&cap);
        make_sink(&sink);
        yudi_icc_census_core_init(&core);
        core.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink,
                                        &cap) == YUDI_ICC_CENSUS_CORE_ERR_READ);
        assert(f.writes == 0u && f.reads == fail_read);
        assert(cap.geometry_count == 1u && cap.geometry.seq == 8u);
        assert(cap.tcs_count == 2u && cap.cmd_count == 20u &&
               cap.summaries == 1u);
        assert(cap.kind_count == 24u && cap.kinds[0] == 'g' &&
               cap.kinds[1] == 't' && cap.kinds[2] == 'c' &&
               cap.kinds[23] == 's');
        assert(cap.tcs[0].masks_valid == 1u &&
               cap.tcs[0].complete_mask == 0xffffu &&
               cap.tcs[0].cmd_status_ok_mask == 0x5555u);
        assert(cap.tcs[1].masks_valid == 0u &&
               cap.tcs[1].complete_mask == 0u &&
               cap.tcs[1].cmd_status_ok_mask == 0u);
        const YudiIccCensusCoreCmd *failed = &cap.cmds[19];
        assert(failed->tcs == 1u && failed->slot == 3u);
        assert(failed->data_status == YUDI_IS_READ_ERROR && failed->data == 0u);
        assert(failed->cmd_status_read == YUDI_IS_READ_NOT_READ);
        assert(failed->cmd_status == 0u);
        assert(cap.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_READ);
        assert(cap.summary.tcs_records == 2u && cap.summary.cmd_records == 20u);
        assert(cap.summary.read_errors == 2u);
        assert(cap.summary.timeout_reads == (m == 1u ? 1u : 0u));
        assert(cap.summary.partial_reads == (m == 2u ? 1u : 0u));
        assert(cap.summary.io_reads == (m == 0u ? 1u : 0u));
    }

    /* Failure on the first TCS header read emits one TCS record with invalid
     * masks and no fabricated command records. */
    {
        uint8_t db[DB_SIZE];
        YudiRpmhPlatformDesc d;
        YudiRpmhPlatformOps ops;
        YudiIccCensusCore core;
        YudiIccCensusCoreSink sink;
        Fake f;
        Capture cap;

        make_cmd_db(db, 0u);
        make_desc(&d, db);
        fake_init(&f, 8u << 12);
        f.fail_at_read = 2u; /* HW_CONFIG succeeds, TCS0 CONTROL fails */
        f.fail_rc = YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT;
        make_ops(&ops, &f);
        capture_init(&cap);
        make_sink(&sink);
        yudi_icc_census_core_init(&core);
        core.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink,
                                        &cap) == YUDI_ICC_CENSUS_CORE_ERR_READ);
        assert(f.reads == 2u && f.writes == 0u);
        assert(cap.geometry_count == 1u && cap.geometry.seq == 8u);
        assert(cap.tcs_count == 1u && cap.cmd_count == 0u &&
               cap.summaries == 1u);
        assert(cap.kind_count == 3u && cap.kinds[0] == 'g' &&
               cap.kinds[1] == 't' && cap.kinds[2] == 's');
        assert(cap.tcs[0].seq == 9u && cap.summary.seq == 10u);
        assert(cap.geometry.hw_read_status == YUDI_IS_READ_OK);
        assert(cap.tcs[0].control_status == YUDI_IS_READ_ERROR);
        assert(cap.tcs[0].control == 0u);
        assert(cap.tcs[0].status_status == YUDI_IS_READ_NOT_READ);
        assert(cap.tcs[0].enabled_status == YUDI_IS_READ_NOT_READ);
        assert(cap.tcs[0].wait_status == YUDI_IS_READ_NOT_READ);
        assert(cap.tcs[0].masks_valid == 0u && cap.tcs[0].complete_mask == 0u);
        assert(cap.summary.read_errors == 4u);
        assert(cap.summary.timeout_reads == 1u);
        assert(cap.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_READ);
    }
}

static void test_invalid_tcs_geometry_and_cmdb_fail_before_reads(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    YudiIccCensusCoreSink sink;
    Fake f;
    Capture cap;

    make_cmd_db(db, 0u);

#define EXPECT_NO_READ(desc_expr, expected_rc) do { \
        YudiRpmhPlatformDesc dtmp; \
        Fake ftmp; \
        YudiRpmhPlatformOps otmp; \
        YudiIccCensusCore ctmp; \
        Capture captmp; \
        fake_init(&ftmp, 8u << 12); \
        make_desc(&dtmp, db); \
        make_ops(&otmp, &ftmp); \
        desc_expr; \
        capture_init(&captmp); \
        yudi_icc_census_core_init(&ctmp); \
        ctmp.next_sequence = 7u; \
        assert(yudi_icc_census_core_run(&ctmp, &otmp, &dtmp, session, \
                                        &sink, &captmp) == (expected_rc)); \
        assert(ftmp.reads == 0u && ftmp.writes == 0u); \
        assert(captmp.geometry_count == 0u); \
        assert(captmp.tcs_count == 0u && captmp.cmd_count == 0u); \
        assert(captmp.have_summary == 1 && captmp.summary.seq == 8u); \
        assert(captmp.kind_count == 1u && captmp.kinds[0] == 's'); \
        assert(captmp.summary.geometry.seq == 0u); \
        assert(captmp.summary.rc == (expected_rc)); \
    } while (0)

    capture_init(&cap);
    make_sink(&sink);
    EXPECT_NO_READ(dtmp.tcs_ids[1] = 32u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.tcs_ids[1] = dtmp.tcs_ids[0],
                   YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.tcs_count = 0u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.tcs_count = 17u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.rsc_domain = 1u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.voter_index = 1u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.tcs_offset = 0x82u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.window_size = 0x100u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.cmd_db_bytes = NULL, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    EXPECT_NO_READ(dtmp.cmd_db_len = 0u, YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);

    /* Bad cmd-db header is reported as invalid evidence and fails closed. */
    {
        uint8_t bad_db[DB_SIZE];
        YudiIccCensusCore c;
        Capture c2;
        make_cmd_db(bad_db, 1u);
        fake_init(&f, 8u << 12);
        make_desc(&d, bad_db);
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.tcs_count == 0u &&
               c2.cmd_count == 0u);
        assert(c2.summary.seq == 8u && c2.summary.rc ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(c2.kind_count == 1u && c2.kinds[0] == 's');
        assert(c2.summary.cmd_db_valid == 0u);
        assert(c2.summary.cmd_db_rc == YUDI_RPMH_PLATFORM_ERR_CMDB);
    }

    /* Invalid ops / malformed ops ABI fail with INPUT before reads. */
    {
        YudiRpmhPlatformOps bad_ops;
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        memset(&bad_ops, 0, sizeof(bad_ops));
        bad_ops.struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
        bad_ops.struct_size = (uint32_t)sizeof(bad_ops);
        bad_ops.ctx = &f;
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &bad_ops, &d, session, &sink,
                                        &c2) == YUDI_ICC_CENSUS_CORE_ERR_INPUT);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_INPUT);
    }

    /* Zero session is unbound and fails before any register read. */
    {
        uint8_t zero_session[16];
        YudiIccCensusCore c;
        Capture c2;
        memset(zero_session, 0, sizeof(zero_session));
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, zero_session, &sink,
                                        &c2) == YUDI_ICC_CENSUS_CORE_ERR_INPUT);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.kind_count == 1u && c2.kinds[0] == 's');
        assert(c2.summary.bound == 0u && c2.summary.rc ==
               YUDI_ICC_CENSUS_CORE_ERR_INPUT);
    }

    /* Post-HW_CONFIG geometry validation: total_tcs mismatch and TCS id out of
     * configured total return -81 after reading only HW_CONFIG. */
    {
        YudiIccCensusCore c;
        Capture c2;
        uint32_t saved_cells[10];
        memcpy(saved_cells, d.cells, sizeof(saved_cells));
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        d.cells[1] = 2u; /* cells sum 7 while descriptor requests 8 TCS */
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 1u && f.writes == 0u && f.read_offsets[0] == 0x0cu);
        assert(c2.tcs_count == 0u && c2.cmd_count == 0u);
        assert(c2.geometry_count == 1u && c2.geometry.seq == 8u);
        assert(c2.summary.seq == 9u && c2.kind_count == 2u);
        assert(c2.kinds[0] == 'g' && c2.kinds[1] == 's');
        assert(c2.geometry.cfg_attempted == 1u);
        assert(c2.geometry.cfg_rc == 0);
        assert(c2.geometry.max_tcs == 8u);
        assert(c2.geometry.total_tcs == 7u);
        assert(c2.summary.geometry.seq == 8u);
        memcpy(d.cells, saved_cells, sizeof(saved_cells));
    }
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        d.cells[1] = 2u; /* parsed total_tcs 7, descriptor asks for 6 */
        d.tcs_count = 6u;
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.kind_count == 1u && c2.kinds[0] == 's');
        assert(c2.tcs_count == 0u && c2.cmd_count == 0u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }
    /* parsed total_tcs 6 is rejected even though descriptor asks for 8. */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        d.cells[1] = 1u; /* cells sum 6 */
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 1u && f.writes == 0u);
        assert(c2.geometry_count == 1u && c2.geometry.seq == 8u);
        assert(c2.summary.seq == 9u && c2.summary.rc ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(c2.tcs_count == 0u && c2.cmd_count == 0u);
        assert(c2.geometry.cfg_rc == 0);
        assert(c2.geometry.total_tcs == 6u && c2.geometry.max_tcs == 8u);
    }
    /* parsed total 8 but descriptor selects only 7 TCS -> descriptor profile
     * failure before HW_CONFIG (summary only, no geometry, zero reads). */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        d.tcs_count = 7u;
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.kind_count == 1u && c2.kinds[0] == 's');
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }
    /* Missing id: 7 replaced with 8 (all <32 unique but not 0..7 order). */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        d.tcs_ids[7] = 8u;
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }
    /* Reversed TCS order 7..0 is a profile failure, not a success. */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        for (unsigned i = 0; i < 8u; ++i) d.tcs_ids[i] = 7u - i;
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }
    /* Out-of-profile id 9 is rejected before collection. */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        make_desc(&d, db);
        d.tcs_ids[7] = 9u;
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 0u && f.writes == 0u);
        assert(c2.geometry_count == 0u && c2.summary.seq == 8u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }
    /* Config parse failure profile: geometry emitted with cfg_attempted=1 and
     * real negative cfg_rc, then summary only (seq 8 -> seq 9). */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 0u); /* max_tcs=0, parser rejects cells sum 8 */
        make_desc(&d, db);
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        assert(f.reads == 1u && f.writes == 0u);
        assert(c2.geometry_count == 1u && c2.geometry.seq == 8u);
        assert(c2.summary.seq == 9u && c2.kind_count == 2u);
        assert(c2.kinds[0] == 'g' && c2.kinds[1] == 's');
        assert(c2.geometry.hw_read_status == YUDI_IS_READ_OK);
        assert(c2.geometry.hw_config == 0u);
        assert(c2.geometry.cfg_attempted == 1u);
        assert(c2.geometry.cfg_rc == -1);
        assert(c2.geometry.max_tcs == 0u && c2.geometry.total_tcs == 0u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }

    /* HW_CONFIG read timeout is a read failure, not geometry zero. It emits
     * geometry seq 8 then summary seq 9, with no TCS/CMD records. */
    {
        YudiIccCensusCore c;
        Capture c2;
        fake_init(&f, 8u << 12);
        f.fail_at_read = 1u;
        f.fail_rc = YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT;
        f.fail_value = 0xffffffffu;
        make_desc(&d, db);
        make_ops(&ops, &f);
        capture_init(&c2);
        yudi_icc_census_core_init(&c);
        c.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&c, &ops, &d, session, &sink, &c2) ==
               YUDI_ICC_CENSUS_CORE_ERR_READ);
        assert(f.reads == 1u && f.writes == 0u);
        assert(c2.geometry_count == 1u && c2.geometry.seq == 8u);
        assert(c2.summary.seq == 9u && c2.kind_count == 2u);
        assert(c2.kinds[0] == 'g' && c2.kinds[1] == 's');
        assert(c2.tcs_count == 0u && c2.cmd_count == 0u);
        assert(c2.geometry.hw_config == 0u);
        assert(c2.geometry.hw_read_status == YUDI_IS_READ_ERROR);
        assert(c2.geometry.hw_read_rc == YUDI_RPMH_PLATFORM_ERR_TIMEOUT);
        assert(c2.geometry.cfg_attempted == 0u);
        assert(c2.geometry.cfg_rc == YUDI_ICC_CENSUS_CORE_ERR_READ);
        assert(c2.geometry.max_tcs == 0u && c2.geometry.total_tcs == 0u);
        assert(c2.summary.geometry.seq == 8u);
        assert(c2.summary.read_errors == 1u && c2.summary.timeout_reads == 1u);
        assert(c2.summary.rc == YUDI_ICC_CENSUS_CORE_ERR_READ);
    }
#undef EXPECT_NO_READ
}

static void test_write_blocked_and_unknown_writer_evidence(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    YudiIccCensusCore core;
    YudiIccCensusCoreSink sink;
    Fake f;
    Capture cap;

    make_cmd_db(db, 0u);
    make_desc(&d, db);
    fake_init(&f, 8u << 12);
    make_ops(&ops, &f);
    capture_init(&cap);
    make_sink(&sink);
    yudi_icc_census_core_init(&core);
    assert(yudi_icc_census_core_write_blocked(&core, &ops, &d, 0x0cu, 1u) ==
           YUDI_ICC_CENSUS_CORE_ERR_BLOCKED);
    assert(core.write_requests_blocked == 1u);
    assert(f.writes == 0u && f.reads == 0u);
    assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink, &cap) ==
           YUDI_ICC_CENSUS_CORE_OK);
    assert(f.writes == 0u);
    assert(cap.summary.write_requests_blocked == 1u);
    assert(cap.summary.write_operations == 0u);
    assert(cap.summary.read_only == 1u);
    assert(cap.summary.rsc_generation_valid == 0u &&
           cap.summary.rsc_generation == 0u);
    assert(cap.summary.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN);
    assert(cap.summary.floor_evidence == YUDI_ICC_CENSUS_NOT_ATTEMPTED);
    assert(cap.summary.floor_bound == 0u &&
           cap.summary.floor_source_ready == 0u);
    assert(cap.summary.ownership == 0u && cap.summary.unified_lock == 0u);
    assert(cap.summary.cross_voter_order == 0u &&
           cap.summary.all_writers_current == 0u);
    assert(cap.summary.unknown_writers_absent == 0u);
    assert(cap.summary.commit_eligible == 0u &&
           cap.summary.send_allowed == 0u &&
           cap.summary.real_ddr_commit == 0u &&
           cap.summary.absolute_commit_allowed == 0u);

    ops.write32 = NULL;
    assert(yudi_icc_census_core_write_blocked(&core, &ops, &d, 0x0cu, 1u) ==
           YUDI_ICC_CENSUS_CORE_ERR_BLOCKED);
    assert(core.write_requests_blocked == 2u && f.writes == 0u);
    assert(yudi_rpmh_platform_write32_blocked(&ops, &d, 0x0cu, 1u) ==
           YUDI_RPMH_PLATFORM_ERR_BLOCKED);
    assert(f.writes == 0u);

    {
        YudiIccCensusRegistry registry;
        YudiIccCensusSummary registry_summary;
        YudiIccCensusWriter unknown;
        assert(yudi_icc_census_registry_known_init(&registry) == 0);
        assert(registry.count == 4u);
        assert(registry.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN);
        memset(&unknown, 0, sizeof(unknown));
        unknown.id = 99u;
        unknown.domain = YUDI_ICC_CENSUS_RSC_APPS;
        unknown.kind = YUDI_ICC_CENSUS_WRITER_UNKNOWN_KIND;
        unknown.static_known = 1u;
        assert(yudi_icc_census_registry_add(&registry, &unknown) ==
               YUDI_ICC_CENSUS_ERR_UNKNOWN_WRITER);
        unknown.kind = YUDI_ICC_CENSUS_WRITER_DIRECT_RPMH;
        unknown.id = YUDI_ICC_CENSUS_WRITER_UNKNOWN;
        assert(yudi_icc_census_registry_add(&registry, &unknown) ==
               YUDI_ICC_CENSUS_ERR_UNKNOWN_WRITER);
        unknown.id = 99u;
        unknown.static_known = 0u;
        assert(yudi_icc_census_registry_add(&registry, &unknown) ==
               YUDI_ICC_CENSUS_ERR_UNKNOWN_WRITER);
        assert(registry.count == 4u);
        assert(yudi_icc_census_registry_summarize(&registry,
                                                  &registry_summary) == 0);
        assert(registry_summary.unknown_writers == YUDI_ICC_CENSUS_UNKNOWN);
        assert(registry_summary.all_system_writers_complete == 0u);
        assert(registry_summary.commit_eligible == 0u);
        assert(registry_summary.send_allowed == 0u &&
               registry_summary.real_ddr_commit == 0u &&
               registry_summary.absolute_commit_allowed == 0u);
    }
}

static void test_sequence_exhaustion_and_sink_failure(void)
{
    uint8_t db[DB_SIZE];
    YudiRpmhPlatformDesc d;
    YudiRpmhPlatformOps ops;
    YudiIccCensusCore core;
    YudiIccCensusCoreSink sink;
    Fake f;
    Capture cap;

    make_cmd_db(db, 0u);
    make_desc(&d, db);
    fake_init(&f, 8u << 12);
    make_ops(&ops, &f);
    capture_init(&cap);
    make_sink(&sink);
    yudi_icc_census_core_init(&core);
    core.next_sequence = UINT32_MAX - 5u;
    assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink, &cap) ==
           YUDI_ICC_CENSUS_CORE_ERR_INPUT);
    assert(core.seq_overflow == 1u);
    assert(cap.geometry_count == 1u);
    assert(cap.geometry.seq == UINT32_MAX - 4u);
    assert(cap.last_seq <= UINT32_MAX);
    assert(cap.kind_count == 1u && cap.kinds[0] == 'g');
    assert(cap.tcs_count == 0u && cap.cmd_count == 0u);
    assert(cap.summaries == 0u);
    assert(yudi_icc_census_core_next_sequence(&core) == 0u);

    /* Geometry is seq 8, TCS0 seq 9, CMD0..2 seq 10..12; failing on the
     * third CMD callback aborts with no summary (truncated log). */
    fake_init(&f, 8u << 12);
    make_ops(&ops, &f);
    capture_init(&cap);
    cap.fail_cmd_at = 3;
    yudi_icc_census_core_init(&core);
    core.next_sequence = 7u;
    assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink, &cap) ==
           YUDI_ICC_CENSUS_CORE_ERR_INPUT);
    assert(cap.geometry_count == 1u && cap.geometry.seq == 8u);
    assert(cap.tcs_count == 1u && cap.tcs[0].seq == 9u);
    assert(cap.cmd_count == 3u && cap.cmds[0].seq == 10u &&
           cap.cmds[2].seq == 12u);
    assert(cap.kind_count == 5u && cap.kinds[0] == 'g' &&
           cap.kinds[1] == 't' && cap.kinds[2] == 'c' &&
           cap.kinds[3] == 'c' && cap.kinds[4] == 'c');
    assert(cap.summaries == 0u && cap.last_seq == 12u);

    /* Geometry callback failure aborts immediately after emitting geometry. */
    fake_init(&f, 8u << 12);
    make_ops(&ops, &f);
    capture_init(&cap);
    cap.fail_geometry = 1;
    yudi_icc_census_core_init(&core);
    core.next_sequence = 7u;
    assert(yudi_icc_census_core_run(&core, &ops, &d, session, &sink, &cap) ==
           YUDI_ICC_CENSUS_CORE_ERR_INPUT);
    assert(f.reads == 1u && f.writes == 0u); /* HW_CONFIG only */
    assert(cap.geometry_count == 1u && cap.geometry.seq == 8u);
    assert(cap.kind_count == 1u && cap.kinds[0] == 'g');
    assert(cap.tcs_count == 0u && cap.cmd_count == 0u &&
           cap.summaries == 0u);

    /* All sink callbacks are mandatory; missing geometry fails before reads. */
    {
        YudiIccCensusCoreSink missing_geometry;
        make_sink(&missing_geometry);
        missing_geometry.geometry = NULL;
        fake_init(&f, 8u << 12);
        make_ops(&ops, &f);
        capture_init(&cap);
        yudi_icc_census_core_init(&core);
        core.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&core, &ops, &d, session,
                                        &missing_geometry, &cap) ==
               YUDI_ICC_CENSUS_CORE_ERR_INPUT);
        assert(f.reads == 0u && f.writes == 0u);
        assert(cap.kind_count == 0u && cap.summaries == 0u);
    }
    {
        YudiIccCensusCoreSink missing_summary;
        make_sink(&missing_summary);
        missing_summary.summary = NULL;
        fake_init(&f, 8u << 12);
        make_ops(&ops, &f);
        capture_init(&cap);
        yudi_icc_census_core_init(&core);
        core.next_sequence = 7u;
        assert(yudi_icc_census_core_run(&core, &ops, &d, session,
                                        &missing_summary, &cap) ==
               YUDI_ICC_CENSUS_CORE_ERR_INPUT);
        assert(f.reads == 0u && f.writes == 0u);
        assert(cap.kind_count == 0u && cap.summaries == 0u);
    }
}

int main(void)
{
    test_normal_read_only_stage40_evidence();
    test_read_failure_partial_and_timeout();
    test_invalid_tcs_geometry_and_cmdb_fail_before_reads();
    test_write_blocked_and_unknown_writer_evidence();
    test_sequence_exhaustion_and_sink_failure();
    puts("PASS: stage40 read-only census core (fake platform, no hardware)");
    return 0;
}
