/* Host tests for the read-only, two-bank RSC sampler core. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "yudi_icc_sampler.h"

#define FAKE_WORDS (YUDI_IS_WINDOW_SIZE / 4u)
#define CAP_VOTERS 2u
#define CAP_ROUNDS 2u
#define CAP_TCS YUDI_IS_MAX_TCS
#define CAP_SLOTS YUDI_IS_MAX_CMDS

static const uint8_t valid_session[YUDI_SESSION_ID_BYTES] = {
    0x22, 0x74, 0x3c, 0x62, 0x49, 0x6d, 0x49, 0x57,
    0x84, 0xf7, 0x9f, 0x51, 0xa1, 0xd5, 0xb2, 0x00
};

typedef struct {
    uint32_t regs[FAKE_WORDS];
    uint32_t fail_offset;
    unsigned reads;
    unsigned reads_by_voter[CAP_VOTERS];
    uint32_t last_offset[CAP_VOTERS];
    unsigned voter_mask;
    uint64_t now;
    unsigned now_calls;
    int now_rc;
    unsigned now_fail_call;
} Fake;

typedef struct {
    unsigned drv_count, tcs_count, cmd_count;
    unsigned calls;
    int sink_rc;
    unsigned fail_at;
    unsigned cmd_seq_errors;

    uint8_t freshness[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint8_t read_status[CAP_VOTERS][CAP_ROUNDS][CAP_TCS][4];
    uint32_t complete_mask[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint32_t cmd_status_ok_mask[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint32_t control[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint8_t group[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint8_t group_offset[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint8_t time_status[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint64_t start_ns[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint64_t end_ns[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint32_t tcs_seq[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];
    uint32_t tcs_drv_seq[CAP_VOTERS][CAP_ROUNDS][CAP_TCS];

    uint8_t cmd_slot_counts[CAP_VOTERS][CAP_ROUNDS][CAP_TCS][CAP_SLOTS];
    uint8_t cmd_field_status[CAP_VOTERS][CAP_ROUNDS][CAP_TCS][CAP_SLOTS][4];
    uint32_t cmd_status_value[CAP_VOTERS][CAP_ROUNDS][CAP_TCS][CAP_SLOTS];

    YudiIccSamplerDrvRecord last_drv;
    YudiIccSamplerTcsRecord last_tcs;
    YudiIccSamplerCmdRecord last_cmd;
} Capture;

static void fake_init(Fake *f)
{
    unsigned i;

    for (i = 0; i < FAKE_WORDS; ++i) f->regs[i] = 0;
    f->fail_offset = UINT32_MAX;
    f->reads = 0;
    f->voter_mask = 0;
    f->now = 0;
    f->now_calls = 0;
    f->now_rc = 0;
    f->now_fail_call = 0;
    for (i = 0; i < CAP_VOTERS; ++i) {
        f->reads_by_voter[i] = 0;
        f->last_offset[i] = 0;
    }
}

static int fake_read(void *ctx, unsigned voter, uint32_t off,
                     uint32_t *value)
{
    Fake *f = ctx;

    if (!f || !value || voter >= CAP_VOTERS ||
        off >= YUDI_IS_WINDOW_SIZE || (off & 3u) != 0)
        return -1;

    ++f->reads;
    ++f->reads_by_voter[voter];
    f->last_offset[voter] = off;
    f->voter_mask |= 1u << voter;
    if (off == f->fail_offset) return -5;
    *value = f->regs[off / 4u];
    return 0;
}

static int fake_now(void *ctx, uint64_t *value)
{
    Fake *f = ctx;

    if (!f || !value) return YUDI_IS_TIME_ERROR;
    ++f->now_calls;
    if (f->now_rc != 0 &&
        (f->now_fail_call == 0 || f->now_fail_call == f->now_calls))
        return f->now_rc;
    f->now += 1000;
    *value = f->now;
    return 0;
}

static void capture_init(Capture *c)
{
    unsigned v, r, t, slot, field;

    c->drv_count = 0;
    c->tcs_count = 0;
    c->cmd_count = 0;
    c->calls = 0;
    c->sink_rc = 0;
    c->fail_at = UINT32_MAX;
    c->cmd_seq_errors = 0;
    for (v = 0; v < CAP_VOTERS; ++v) {
        for (r = 0; r < CAP_ROUNDS; ++r) {
            for (t = 0; t < CAP_TCS; ++t) {
                c->freshness[v][r][t] = 0;
                c->complete_mask[v][r][t] = 0;
                c->cmd_status_ok_mask[v][r][t] = 0;
                c->control[v][r][t] = 0;
                c->group[v][r][t] = 0;
                c->group_offset[v][r][t] = 0;
                c->time_status[v][r][t] = 0;
                c->start_ns[v][r][t] = 0;
                c->end_ns[v][r][t] = 0;
                c->tcs_seq[v][r][t] = 0;
                c->tcs_drv_seq[v][r][t] = 0;
                for (field = 0; field < 4; ++field)
                    c->read_status[v][r][t][field] = 0;
                for (slot = 0; slot < CAP_SLOTS; ++slot) {
                    c->cmd_slot_counts[v][r][t][slot] = 0;
                    c->cmd_status_value[v][r][t][slot] = 0;
                    for (field = 0; field < 4; ++field)
                        c->cmd_field_status[v][r][t][slot][field] = 0;
                }
            }
        }
    }
}

static int capture_enter(Capture *c)
{
    ++c->calls;
    if (c->sink_rc != 0 && c->calls == c->fail_at) return c->sink_rc;
    return 0;
}

static int capture_drv(void *ctx, const YudiIccSamplerDrvRecord *rec)
{
    Capture *c = ctx;
    int rc;

    assert(c && rec);
    assert(rec->voter < CAP_VOTERS && rec->round < CAP_ROUNDS);
    rc = capture_enter(c);
    ++c->drv_count;
    c->last_drv.seq = rec->seq;
    c->last_drv.drv_seq = rec->drv_seq;
    c->last_drv.irq_enable = rec->irq_enable;
    c->last_drv.irq_status = rec->irq_status;
    c->last_drv.start_ns = rec->start_ns;
    c->last_drv.end_ns = rec->end_ns;
    c->last_drv.voter = rec->voter;
    c->last_drv.round = rec->round;
    c->last_drv.time_status = rec->time_status;
    c->last_drv.irq_enable_status = rec->irq_enable_status;
    c->last_drv.irq_status_status = rec->irq_status_status;
    return rc;
}

static int capture_tcs(void *ctx, const YudiIccSamplerTcsRecord *rec)
{
    Capture *c = ctx;
    unsigned v, r, t;
    int rc;

    assert(c && rec);
    v = rec->voter;
    r = rec->round;
    t = rec->tcs;
    assert(v < CAP_VOTERS && r < CAP_ROUNDS && t < CAP_TCS);
    rc = capture_enter(c);
    ++c->tcs_count;
    c->freshness[v][r][t] = rec->freshness;
    c->read_status[v][r][t][0] = rec->control_status;
    c->read_status[v][r][t][1] = rec->status_status;
    c->read_status[v][r][t][2] = rec->enabled_status;
    c->read_status[v][r][t][3] = rec->wait_status;
    c->complete_mask[v][r][t] = rec->complete_mask;
    c->cmd_status_ok_mask[v][r][t] = rec->cmd_status_ok_mask;
    c->control[v][r][t] = rec->control;
    c->group[v][r][t] = rec->group;
    c->group_offset[v][r][t] = rec->group_offset;
    c->time_status[v][r][t] = rec->time_status;
    c->start_ns[v][r][t] = rec->start_ns;
    c->end_ns[v][r][t] = rec->end_ns;
    c->tcs_seq[v][r][t] = rec->seq;
    c->tcs_drv_seq[v][r][t] = rec->drv_seq;
    c->last_tcs.seq = rec->seq;
    c->last_tcs.drv_seq = rec->drv_seq;
    c->last_tcs.complete_mask = rec->complete_mask;
    c->last_tcs.cmd_status_ok_mask = rec->cmd_status_ok_mask;
    c->last_tcs.control = rec->control;
    c->last_tcs.status = rec->status;
    c->last_tcs.enabled = rec->enabled;
    c->last_tcs.wait_mask = rec->wait_mask;
    c->last_tcs.start_ns = rec->start_ns;
    c->last_tcs.end_ns = rec->end_ns;
    c->last_tcs.voter = rec->voter;
    c->last_tcs.round = rec->round;
    c->last_tcs.tcs = rec->tcs;
    c->last_tcs.group = rec->group;
    c->last_tcs.group_offset = rec->group_offset;
    c->last_tcs.freshness = rec->freshness;
    c->last_tcs.time_status = rec->time_status;
    c->last_tcs.control_status = rec->control_status;
    c->last_tcs.status_status = rec->status_status;
    c->last_tcs.enabled_status = rec->enabled_status;
    c->last_tcs.wait_status = rec->wait_status;
    return rc;
}

static int capture_cmd(void *ctx, const YudiIccSamplerCmdRecord *rec)
{
    Capture *c = ctx;
    unsigned v, r, t, slot;
    int rc;

    assert(c && rec);
    v = rec->voter;
    r = rec->round;
    t = rec->tcs;
    slot = rec->slot;
    assert(v < CAP_VOTERS && r < CAP_ROUNDS &&
           t < CAP_TCS && slot < CAP_SLOTS);
    rc = capture_enter(c);
    ++c->cmd_count;
    ++c->cmd_slot_counts[v][r][t][slot];
    c->cmd_field_status[v][r][t][slot][0] = rec->msgid_status;
    c->cmd_field_status[v][r][t][slot][1] = rec->addr_status;
    c->cmd_field_status[v][r][t][slot][2] = rec->data_status;
    c->cmd_field_status[v][r][t][slot][3] = rec->cmd_status_read;
    c->cmd_status_value[v][r][t][slot] = rec->cmd_status;
    if (rec->seq != c->tcs_seq[v][r][t] ||
        rec->drv_seq != c->tcs_drv_seq[v][r][t])
        ++c->cmd_seq_errors;

    c->last_cmd.seq = rec->seq;
    c->last_cmd.drv_seq = rec->drv_seq;
    c->last_cmd.msgid = rec->msgid;
    c->last_cmd.addr = rec->addr;
    c->last_cmd.data = rec->data;
    c->last_cmd.cmd_status = rec->cmd_status;
    c->last_cmd.voter = rec->voter;
    c->last_cmd.round = rec->round;
    c->last_cmd.tcs = rec->tcs;
    c->last_cmd.slot = rec->slot;
    c->last_cmd.msgid_status = rec->msgid_status;
    c->last_cmd.addr_status = rec->addr_status;
    c->last_cmd.data_status = rec->data_status;
    c->last_cmd.cmd_status_read = rec->cmd_status_read;
    return rc;
}

static YudiIccSamplerIo make_io(Fake *f)
{
    YudiIccSamplerIo io;

    io.read_reg = fake_read;
    io.now_ns = fake_now;
    io.ctx = f;
    return io;
}

static YudiIccSamplerSink make_sink(void)
{
    YudiIccSamplerSink sink;

    sink.drv = capture_drv;
    sink.tcs = capture_tcs;
    sink.cmd = capture_cmd;
    return sink;
}

static int init_default(YudiIccSampler *s,
                        const uint8_t session[YUDI_SESSION_ID_BYTES],
                        const YudiIccSamplerVoterConfig *voters,
                        unsigned voter_count, unsigned rounds,
                        Fake *f, Capture *c)
{
    YudiIccSamplerIo io = make_io(f);
    YudiIccSamplerSink sink = make_sink();

    return yudi_icc_sampler_init(s, session, voters, voter_count, rounds,
                                 &io, &sink, c);
}

static void setup_voters(YudiIccSamplerVoterConfig voters[CAP_VOTERS])
{
    assert(yudi_icc_sampler_voter_config(0, &voters[0]) == YUDI_IS_OK);
    assert(yudi_icc_sampler_voter_config(1, &voters[1]) == YUDI_IS_OK);
    voters[0].hw_config = 8u << 12;
    voters[1].hw_config = 2;
}

static uint32_t tcs_offset(const YudiIccSamplerVoterConfig *v,
                           unsigned tcs, uint32_t reg)
{
    uint32_t off = 0;

    assert(yudi_icc_rsc_reg_offset(v->tcs_offset, tcs,
                                   YUDI_ICC_MAX_CMDS, reg, &off) == 0);
    assert(off < YUDI_IS_WINDOW_SIZE);
    return off;
}

static uint32_t cmd_offset(const YudiIccSamplerVoterConfig *v,
                           unsigned tcs, unsigned slot, uint32_t reg)
{
    uint32_t off = 0;

    assert(yudi_icc_rsc_reg_offset(v->tcs_offset, tcs, slot, reg, &off) == 0);
    assert(off < YUDI_IS_WINDOW_SIZE);
    return off;
}

static void prefill_complete(Fake *f,
                             const YudiIccSamplerVoterConfig *v,
                             unsigned total_tcs)
{
    unsigned tcs, slot;

    for (tcs = 0; tcs < total_tcs; ++tcs) {
        for (slot = 0; slot < YUDI_IS_MAX_CMDS; ++slot) {
            uint32_t off = cmd_offset(v, tcs, slot, YUDI_RSC_CMD_STATUS);
            f->regs[off / 4u] = YUDI_RSC_CMD_STATUS_COMPLETE;
        }
    }
}

static void test_fixed_voter_configs(void)
{
    static const uint32_t apps_cells[10] = {
        2, 3, 0, 2, 1, 2, 3, 0, 4, 1
    };
    static const uint32_t display_cells[10] = {
        2, 0, 0, 1, 1, 1, 3, 0, 4, 0
    };
    YudiIccSamplerVoterConfig v;
    unsigned i;

    assert(yudi_icc_sampler_voter_config(0, &v) == YUDI_IS_OK);
    assert(v.controller_base == 0x17a00000u);
    assert(v.drv_window_base == 0x17a20000u);
    assert(v.drv_index == 2 && v.drv_id == 2);
    assert(v.tcs_offset == 0xd00u);
    assert(v.wait_mask == 3 && v.voter_index == 0);
    for (i = 0; i < 10; ++i) assert(v.cells[i] == apps_cells[i]);

    assert(yudi_icc_sampler_voter_config(1, &v) == YUDI_IS_OK);
    assert(v.controller_base == 0xaf20000u);
    assert(v.drv_window_base == 0xaf20000u);
    assert(v.drv_index == 0 && v.drv_id == 0);
    assert(v.tcs_offset == 0x1c00u);
    assert(v.wait_mask == 1 && v.voter_index == 1);
    for (i = 0; i < 10; ++i) assert(v.cells[i] == display_cells[i]);

    assert(yudi_icc_sampler_voter_config(2, &v) == YUDI_IS_ERR_INPUT);
    assert(yudi_icc_sampler_voter_config(0, NULL) == YUDI_IS_ERR_INPUT);
}

static void test_init_geometry_and_input_validation(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSamplerVoterConfig bad;
    YudiIccSampler s;
    YudiIccSamplerIo io;
    YudiIccSamplerSink sink;
    Fake f;
    Capture c;
    uint8_t zero_session[YUDI_SESSION_ID_BYTES];
    unsigned i;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    for (i = 0; i < YUDI_SESSION_ID_BYTES; ++i) zero_session[i] = 0;

    assert(init_default(&s, valid_session, &voters[0], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    assert(s.parsed[0].total_tcs == 8);
    assert(s.parsed[0].max_tcs == 8);
    assert(s.parsed[0].group[YUDI_ICC_TCS_ACTIVE].offset == 0);
    assert(s.parsed[0].group[YUDI_ICC_TCS_ACTIVE].count == 3);
    assert(s.parsed[0].group[YUDI_ICC_TCS_SLEEP].offset == 3);
    assert(s.parsed[0].group[YUDI_ICC_TCS_WAKE].offset == 5);
    assert(s.parsed[0].group[YUDI_ICC_TCS_FAST_PATH].offset == 7);

    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    /* Arrays retain the physical voter slot even for a display-only run. */
    assert(s.voter_count == 1 && s.config[1].voter_index == 1);
    assert(s.parsed[0].total_tcs == 0);
    assert(s.parsed[1].total_tcs == 2);
    assert(s.parsed[1].group[YUDI_ICC_TCS_SLEEP].offset == 0);
    assert(s.parsed[1].group[YUDI_ICC_TCS_WAKE].offset == 1);

    s.sequence = 77;
    assert(init_default(&s, zero_session, voters, 2, 2, &f, &c) ==
           YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    s.sequence = 77;
    assert(init_default(&s, NULL, voters, 2, 2, &f, &c) ==
           YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    s.sequence = 77;
    assert(init_default(&s, valid_session, voters, 0, 2, &f, &c) ==
           YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    s.sequence = 77;
    assert(init_default(&s, valid_session, voters, 3, 2, &f, &c) ==
           YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    s.sequence = 77;
    assert(init_default(&s, valid_session, voters, 2, 0, &f, &c) ==
           YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    s.sequence = 77;
    assert(init_default(&s, valid_session, voters, 2, 3, &f, &c) ==
           YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    io = make_io(&f);
    sink = make_sink();
    s.sequence = 77;
    assert(yudi_icc_sampler_init(&s, valid_session, voters, 2, 2,
                                 NULL, &sink, &c) == YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    s.sequence = 77;
    assert(yudi_icc_sampler_init(&s, valid_session, NULL, 2, 2,
                                 &io, &sink, &c) == YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    io.read_reg = NULL;
    s.sequence = 77;
    assert(yudi_icc_sampler_init(&s, valid_session, voters, 2, 2,
                                 &io, &sink, &c) == YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    io = make_io(&f);
    io.now_ns = NULL;
    s.sequence = 77;
    assert(yudi_icc_sampler_init(&s, valid_session, voters, 2, 2,
                                 &io, &sink, &c) == YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    io = make_io(&f);
    sink.drv = NULL;
    s.sequence = 77;
    assert(yudi_icc_sampler_init(&s, valid_session, voters, 2, 2,
                                 &io, &sink, &c) == YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);

    sink = make_sink();
    s.sequence = 77;
    assert(yudi_icc_sampler_init(&s, valid_session, voters, 2, 2,
                                 &io, NULL, &c) == YUDI_IS_ERR_INPUT);
    assert(s.sequence == 0);
    assert(yudi_icc_sampler_init(NULL, valid_session, voters, 2, 2,
                                 &io, &sink, &c) == YUDI_IS_ERR_INPUT);

    bad = voters[0];
    bad.tcs_offset = YUDI_IS_WINDOW_SIZE;
    s.sequence = 77;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    bad.tcs_offset = 0xfffffff0u;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    bad.tcs_offset = 0xff00u;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    /* TCS0 fits, but the last of eight TCS does not. */
    bad = voters[0];
    bad.tcs_offset = 0xf000u;
    assert(yudi_icc_rsc_reg_offset(bad.tcs_offset, 0, 15,
                                   YUDI_RSC_CMD_STATUS, &(uint32_t){0}) == 0);
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    bad.tcs_offset = 0xd01u;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    bad.hw_config = 0;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    bad.voter_index = 2;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);

    {
        YudiIccSamplerVoterConfig duplicate[CAP_VOTERS];

        duplicate[0] = voters[0];
        duplicate[1] = voters[1];
        duplicate[1].voter_index = 0;
        assert(init_default(&s, valid_session, duplicate, 2, 2, &f, &c) ==
               YUDI_IS_ERR_GEOMETRY);
        assert(s.sequence == 0);
    }
    assert(s.sequence == 0);

    bad = voters[0];
    bad.drv_id = 4;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    bad.wait_mask = 8;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    bad = voters[0];
    for (i = 0; i < 10; ++i) bad.cells[i] = 0;
    bad.cells[0] = YUDI_ICC_TCS_ACTIVE;
    bad.cells[1] = 16;
    bad.cells[2] = YUDI_ICC_TCS_SLEEP;
    bad.cells[3] = 1;
    bad.hw_config = 63u << 12;
    assert(init_default(&s, valid_session, &bad, 1, 2, &f, &c) ==
           YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0);

    /* A runtime mutation is rejected before this round consumes a sequence. */
    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    assert(init_default(&s, valid_session, voters, 1, 2, &f, &c) ==
           YUDI_IS_OK);
    s.config[0].tcs_offset = 0xfffffff0u;
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0 && s.next_round == 0);
    assert(f.reads == 0 && c.calls == 0);

    /* The same preflight covers a later voter before any earlier one starts. */
    assert(init_default(&s, valid_session, voters, 2, 2, &f, &c) ==
           YUDI_IS_OK);
    s.config[1].tcs_offset = 0xff00u;
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_ERR_GEOMETRY);
    assert(s.sequence == 0 && f.reads == 0 && c.calls == 0);
}

static void test_display_round_counts_and_baseline(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    unsigned tcs, slot;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);

    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.read_errors == 0);
    assert(s.sequence == 3 && s.next_round == 1);
    assert(s.drv_records == 1 && s.tcs_records == 2);
    assert(s.cmd_records == 32);
    assert(c.drv_count == 1 && c.tcs_count == 2 && c.cmd_count == 32);
    assert(c.calls == 35);
    assert(c.cmd_seq_errors == 0);
    assert(f.reads == 2 + 2 * (4 + 64));
    assert(f.reads_by_voter[0] == 0);
    assert(f.reads_by_voter[1] == f.reads);
    assert(f.voter_mask == (1u << 1));
    assert(f.last_offset[1] ==
           cmd_offset(&voters[1], 1, 15, YUDI_RSC_CMD_STATUS));
    assert(f.now_calls == 6);

    assert(c.last_drv.seq == 1 && c.last_drv.drv_seq == 1);
    assert(c.last_drv.irq_enable_status == YUDI_IS_READ_OK);
    assert(c.last_drv.irq_status_status == YUDI_IS_READ_OK);
    assert(c.last_drv.voter == 1 && c.last_drv.round == 0);
    assert(c.last_drv.time_status == YUDI_IS_TIME_OK);
    assert(c.last_drv.start_ns != 0 && c.last_drv.end_ns > c.last_drv.start_ns);

    for (tcs = 0; tcs < 2; ++tcs) {
        assert(c.freshness[1][0][tcs] == YUDI_IS_FRESH_BASELINE);
        assert(c.tcs_seq[1][0][tcs] == tcs + 2);
        assert(c.tcs_drv_seq[1][0][tcs] == 1);
        assert(c.complete_mask[1][0][tcs] == 0xffffu);
        assert(c.cmd_status_ok_mask[1][0][tcs] == 0xffffu);
        assert(c.time_status[1][0][tcs] == YUDI_IS_TIME_OK);
        assert(c.end_ns[1][0][tcs] > c.start_ns[1][0][tcs]);
        assert(s.valid[1][0][tcs] == 1);
        assert(s.complete[1][0][tcs] == 1);
        for (slot = 0; slot < 4; ++slot)
            assert(c.read_status[1][0][tcs][slot] == YUDI_IS_READ_OK);
        for (slot = 0; slot < 16; ++slot) {
            assert(c.cmd_slot_counts[1][0][tcs][slot] == 1);
            assert(c.cmd_field_status[1][0][tcs][slot][0] ==
                   YUDI_IS_READ_OK);
            assert(c.cmd_field_status[1][0][tcs][slot][1] ==
                   YUDI_IS_READ_OK);
            assert(c.cmd_field_status[1][0][tcs][slot][2] ==
                   YUDI_IS_READ_OK);
            assert(c.cmd_field_status[1][0][tcs][slot][3] ==
                   YUDI_IS_READ_OK);
        }
    }
    assert(c.group[1][0][0] == YUDI_ICC_TCS_SLEEP);
    assert(c.group_offset[1][0][0] == 0);
    assert(c.group[1][0][1] == YUDI_ICC_TCS_WAKE);
    assert(c.group_offset[1][0][1] == 1);
    assert(c.cmd_status_value[1][0][0][0] ==
           YUDI_RSC_CMD_STATUS_COMPLETE);

    /* Successful zero status is a valid read, not a read error. */
    f.fail_offset = UINT32_MAX;
    f.regs[cmd_offset(&voters[1], 0, 0, YUDI_RSC_CMD_STATUS) / 4u] = 0;
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(s.read_errors == 0);
    assert(s.complete[1][1][0] == 1);
    assert(c.freshness[1][1][0] == YUDI_IS_FRESH_CHANGED);
    assert(c.cmd_field_status[1][1][0][0][3] == YUDI_IS_READ_OK);
    assert((c.complete_mask[1][1][0] & 1u) == 0);
    assert((c.cmd_status_ok_mask[1][1][0] & 1u) != 0);

    assert(c.last_tcs.voter == 1 && c.last_tcs.round == 1 &&
           c.last_tcs.tcs == 1);
    assert(c.last_cmd.voter == 1 && c.last_cmd.round == 1 &&
           c.last_cmd.tcs == 1 && c.last_cmd.slot == 15);
}

static void test_stable_and_changed_rounds(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    unsigned tcs, slot;
    uint32_t off;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(s.read_errors == 0 && s.sequence == 6 && s.next_round == 2);
    assert(s.drv_records == 2 && s.tcs_records == 4 && s.cmd_records == 64);
    assert(c.drv_count == 2 && c.tcs_count == 4 && c.cmd_count == 64);
    for (tcs = 0; tcs < 2; ++tcs)
        assert(c.freshness[1][1][tcs] == YUDI_IS_FRESH_STABLE);

    fake_init(&f);
    capture_init(&c);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    /* Stale test values must not be compared with an invalid baseline. */
    s.values[1][0][0].data[0] = 0xdeadbeefu;
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(c.freshness[1][0][0] == YUDI_IS_FRESH_BASELINE);

    off = cmd_offset(&voters[1], 0, 0, YUDI_RSC_CMD_DATA);
    f.regs[off / 4u] = 0x12345678u;
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(c.freshness[1][1][0] == YUDI_IS_FRESH_CHANGED);
    assert(c.freshness[1][1][1] == YUDI_IS_FRESH_STABLE);
    assert(c.cmd_count == 64 && c.cmd_seq_errors == 0);
    for (slot = 0; slot < 16; ++slot)
        assert(c.cmd_slot_counts[1][1][0][slot] == 1);
}

static void run_single_field_change(unsigned field_kind)
{
    static const uint32_t tcs_regs[4] = {
        YUDI_RSC_CONTROL, YUDI_RSC_STATUS,
        YUDI_RSC_CMD_ENABLE, YUDI_RSC_WAIT_COMPLETE
    };
    static const uint32_t cmd_regs[4] = {
        YUDI_RSC_CMD_MSGID, YUDI_RSC_CMD_ADDR,
        YUDI_RSC_CMD_DATA, YUDI_RSC_CMD_STATUS
    };
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    uint32_t off;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);

    if (field_kind < 4) {
        off = tcs_offset(&voters[1], 0, tcs_regs[field_kind]);
    } else {
        off = cmd_offset(&voters[1], 0, 0, cmd_regs[field_kind - 4]);
    }
    f.regs[off / 4u] ^= 1u;
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(c.freshness[1][1][0] == YUDI_IS_FRESH_CHANGED);
    assert(c.freshness[1][1][1] == YUDI_IS_FRESH_STABLE);
    assert(c.cmd_slot_counts[1][1][0][15] == 1);
}

static void test_every_compared_field_detects_change(void)
{
    unsigned kind;

    for (kind = 0; kind < 8; ++kind) run_single_field_change(kind);
}

static void test_read_failures_stay_incomplete_and_continue(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    uint32_t off;
    unsigned slot;

    /* A current-round command-status failure. */
    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    off = cmd_offset(&voters[1], 0, 0, YUDI_RSC_CMD_STATUS);
    f.fail_offset = off;
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(s.read_errors == 1 && s.sequence == 6 && s.next_round == 2);
    assert(s.cmd_records == 64 && c.cmd_count == 64);
    assert(f.reads == 2 * (2 + 2 * (4 + 64)));
    assert(c.freshness[1][1][0] == YUDI_IS_FRESH_INCOMPLETE);
    assert(c.freshness[1][1][1] == YUDI_IS_FRESH_STABLE);
    assert(c.cmd_field_status[1][1][0][0][3] == YUDI_IS_READ_ERROR);
    assert(c.cmd_status_value[1][1][0][0] == 0);
    assert(c.cmd_field_status[1][1][0][1][3] == YUDI_IS_READ_OK);
    assert(s.values[1][1][0].cmd_status[0] == 0);
    assert(s.values[1][0][0].cmd_status[0] ==
           YUDI_RSC_CMD_STATUS_COMPLETE);
    assert(s.complete[1][1][0] == 0 && s.valid[1][1][0] == 1);
    assert((c.complete_mask[1][1][0] & 1u) == 0);
    assert((c.cmd_status_ok_mask[1][1][0] & 1u) == 0);
    for (slot = 1; slot < 16; ++slot) {
        assert(c.cmd_slot_counts[1][1][0][slot] == 1);
        assert((c.complete_mask[1][1][0] & (1u << slot)) != 0);
        assert((c.cmd_status_ok_mask[1][1][0] & (1u << slot)) != 0);
    }
    assert(c.cmd_slot_counts[1][1][1][15] == 1);

    /* A complete current round cannot erase an incomplete previous round. */
    fake_init(&f);
    capture_init(&c);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    f.fail_offset = cmd_offset(&voters[1], 0, 0, YUDI_RSC_CMD_MSGID);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.read_errors == 1);
    assert(c.freshness[1][0][0] == YUDI_IS_FRESH_INCOMPLETE);
    assert(c.freshness[1][0][1] == YUDI_IS_FRESH_BASELINE);
    f.fail_offset = UINT32_MAX;
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(s.read_errors == 1);
    assert(s.complete[1][1][0] == 1);
    assert(c.freshness[1][1][0] == YUDI_IS_FRESH_INCOMPLETE);
    assert(c.freshness[1][1][1] == YUDI_IS_FRESH_STABLE);
    assert(c.cmd_count == 64);
}

static void test_tcs_and_drv_failures_do_not_abort_round(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    uint32_t off;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    off = tcs_offset(&voters[1], 0, YUDI_RSC_CONTROL);
    f.fail_offset = off;
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.read_errors == 1 && s.sequence == 3 && s.next_round == 1);
    assert(c.freshness[1][0][0] == YUDI_IS_FRESH_INCOMPLETE);
    assert(c.freshness[1][0][1] == YUDI_IS_FRESH_BASELINE);
    assert(c.read_status[1][0][0][0] == YUDI_IS_READ_ERROR);
    assert(c.control[1][0][0] == 0);
    assert(s.values[1][0][0].control == 0);
    assert(s.complete[1][0][0] == 0 && s.valid[1][0][0] == 1);
    assert(c.cmd_count == 32 && c.tcs_count == 2);
    assert(c.cmd_slot_counts[1][0][0][15] == 1);
    assert(c.cmd_slot_counts[1][0][1][15] == 1);

    fake_init(&f);
    capture_init(&c);
    prefill_complete(&f, &voters[1], 2);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    f.fail_offset = 0x04; /* DRV IRQ_STATUS, not a per-TCS register. */
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.read_errors == 1 && s.sequence == 3);
    assert(c.last_drv.irq_status_status == YUDI_IS_READ_ERROR);
    assert(c.last_drv.irq_status == 0);
    assert(c.last_drv.irq_enable_status == YUDI_IS_READ_OK);
    assert(c.tcs_count == 2 && c.cmd_count == 32);
    assert(c.freshness[1][0][0] == YUDI_IS_FRESH_BASELINE);
    assert(c.freshness[1][0][1] == YUDI_IS_FRESH_BASELINE);
}

static void test_round_state_and_sequence_exhaustion(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);

    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_ERR_STATE);
    assert(s.sequence == 0 && s.next_round == 0 && f.reads == 0);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_ERR_STATE);
    assert(s.sequence == 3 && s.next_round == 1);
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 2) == YUDI_IS_ERR_STATE);
    assert(s.sequence == 6 && s.next_round == 2);

    assert(init_default(&s, valid_session, &voters[1], 1, 1, &f, &c) ==
           YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_ERR_STATE);
    assert(s.sequence == 3);

    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    s.sequence = UINT32_MAX;
    {
        unsigned calls_before = c.calls;
        unsigned reads_before = f.reads;
        assert(yudi_icc_sampler_round(&s, 1) == YUDI_IS_ERR_SEQUENCE);
        assert(s.sequence == UINT32_MAX);
        assert(s.next_round == 1);
        assert(c.calls == calls_before);
        assert(f.reads == reads_before);
    }
}

static void test_sink_error_aborts_without_later_records(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    c.sink_rc = -17;
    c.fail_at = 3; /* DRV, TCS0, then command slot 0. */

    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_ERR_SINK);
    assert(c.calls == 3);
    assert(c.drv_count == 1 && c.tcs_count == 1 && c.cmd_count == 1);
    assert(c.cmd_slot_counts[1][0][0][0] == 1);
    assert(c.cmd_slot_counts[1][0][0][1] == 0);
    assert(c.cmd_slot_counts[1][0][1][0] == 0);
    assert(s.drv_records == 1 && s.tcs_records == 1);
    assert(s.cmd_records == 0);
    assert(s.sequence == 2 && s.next_round == 0);
}

static void test_time_failures_are_nonfatal(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    unsigned tcs;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    f.now_rc = YUDI_IS_TIME_UNAVAILABLE;
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.read_errors == 0 && s.sequence == 3);
    assert(c.drv_count == 1 && c.tcs_count == 2 && c.cmd_count == 32);
    assert(c.last_drv.time_status == YUDI_IS_TIME_UNAVAILABLE);
    assert(c.last_drv.start_ns == 0 && c.last_drv.end_ns == 0);
    for (tcs = 0; tcs < 2; ++tcs) {
        assert(c.time_status[1][0][tcs] == YUDI_IS_TIME_UNAVAILABLE);
        assert(c.start_ns[1][0][tcs] == 0);
        assert(c.end_ns[1][0][tcs] == 0);
    }

    fake_init(&f);
    capture_init(&c);
    assert(init_default(&s, valid_session, &voters[1], 1, 2, &f, &c) ==
           YUDI_IS_OK);
    f.now_rc = -7;
    f.now_fail_call = 1; /* Only the first DRV start timestamp fails. */
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.read_errors == 0);
    assert(c.last_drv.time_status == YUDI_IS_TIME_ERROR);
    assert(c.last_drv.start_ns == 0 && c.last_drv.end_ns != 0);
}

static void test_two_voters_share_sequence_space(void)
{
    YudiIccSamplerVoterConfig voters[CAP_VOTERS];
    YudiIccSampler s;
    Fake f;
    Capture c;
    unsigned tcs;

    fake_init(&f);
    capture_init(&c);
    setup_voters(voters);
    assert(init_default(&s, valid_session, voters, 2, 1, &f, &c) ==
           YUDI_IS_OK);
    assert(yudi_icc_sampler_round(&s, 0) == YUDI_IS_OK);
    assert(s.sequence == 12 && s.next_round == 1);
    assert(s.drv_records == 2 && s.tcs_records == 10);
    assert(s.cmd_records == 160 && s.read_errors == 0);
    assert(c.drv_count == 2 && c.tcs_count == 10 && c.cmd_count == 160);
    assert(c.cmd_seq_errors == 0);
    assert(f.voter_mask == 3);
    assert(s.parsed[0].total_tcs == 8 && s.parsed[1].total_tcs == 2);
    for (tcs = 0; tcs < 8; ++tcs) {
        assert(c.freshness[0][0][tcs] == YUDI_IS_FRESH_BASELINE);
        assert(c.tcs_seq[0][0][tcs] == tcs + 2);
        assert(c.tcs_drv_seq[0][0][tcs] == 1);
    }
    assert(c.group[0][0][3] == YUDI_ICC_TCS_SLEEP);
    assert(c.group_offset[0][0][3] == 3);
    assert(c.group[0][0][5] == YUDI_ICC_TCS_WAKE);
    assert(c.group_offset[0][0][5] == 5);
    assert(c.group[0][0][7] == YUDI_ICC_TCS_FAST_PATH);
    assert(c.group_offset[0][0][7] == 7);
    for (tcs = 0; tcs < 2; ++tcs) {
        assert(c.freshness[1][0][tcs] == YUDI_IS_FRESH_BASELINE);
        assert(c.tcs_seq[1][0][tcs] == 11 + tcs);
        assert(c.tcs_drv_seq[1][0][tcs] == 10);
    }
}

int main(void)
{
    test_fixed_voter_configs();
    test_init_geometry_and_input_validation();
    test_display_round_counts_and_baseline();
    test_stable_and_changed_rounds();
    test_every_compared_field_detects_change();
    test_read_failures_stay_incomplete_and_continue();
    test_tcs_and_drv_failures_do_not_abort_round();
    test_round_state_and_sequence_exhaustion();
    test_sink_error_aborts_without_later_records();
    test_time_failures_are_nonfatal();
    test_two_voters_share_sequence_space();
    puts("PASS: yudi ICC sampler geometry, sequence, reads and freshness");
    return 0;
}
