/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read-only RSC sampling core. No allocation, libc memory operations or MMIO
 * writes belong in this file. Offsets are relative to each mapped DRV window. */
#include "yudi_icc_sampler.h"

#define SAMPLER_CELLS 10u
#define SAMPLER_TCS_REGS 4u

static const uint32_t tcs_regs[SAMPLER_TCS_REGS] = {
    YUDI_RSC_CONTROL,
    YUDI_RSC_STATUS,
    YUDI_RSC_CMD_ENABLE,
    YUDI_RSC_WAIT_COMPLETE
};

static void copy_cells(const uint32_t source[SAMPLER_CELLS],
                       uint32_t destination[SAMPLER_CELLS])
{
    unsigned i;

    for (i = 0; i < SAMPLER_CELLS; ++i) destination[i] = source[i];
}

static int session_nonzero(const uint8_t session[YUDI_SESSION_ID_BYTES])
{
    unsigned i;
    uint8_t seen = 0;

    for (i = 0; i < YUDI_SESSION_ID_BYTES; ++i) seen |= session[i];
    return seen != 0;
}

static void clear_state(YudiIccSampler *s)
{
    unsigned v, r, t, i;

    s->voter_count = 0;
    s->rounds = 0;
    s->next_round = 0;
    s->sequence = 0;
    s->drv_records = 0;
    s->tcs_records = 0;
    s->cmd_records = 0;
    s->read_errors = 0;
    for (v = 0; v < YUDI_IS_MAX_VOTERS; ++v) {
        YudiIccSamplerVoterConfig *config = &s->config[v];
        YudiIccRscConfig *parsed = &s->parsed[v];

        config->controller_base = 0;
        config->drv_window_base = 0;
        config->tcs_offset = 0;
        config->hw_config = 0;
        config->wait_mask = 0;
        config->drv_index = 0;
        config->drv_id = 0;
        config->voter_index = 0;
        parsed->drv_id = 0;
        parsed->max_tcs = 0;
        parsed->ncpt = 0;
        parsed->total_tcs = 0;
        for (i = 0; i < SAMPLER_CELLS; ++i) config->cells[i] = 0;
        for (i = 0; i < YUDI_ICC_TCS_TYPES; ++i) {
            parsed->group[i].offset = 0;
            parsed->group[i].count = 0;
        }
        for (r = 0; r < YUDI_IS_ROUNDS; ++r) {
            for (t = 0; t < YUDI_IS_MAX_TCS; ++t) {
                s->valid[v][r][t] = 0;
                s->complete[v][r][t] = 0;
            }
        }
    }
}

int yudi_icc_sampler_voter_config(unsigned voter,
                                  YudiIccSamplerVoterConfig *out)
{
    if (!out || voter >= YUDI_IS_MAX_VOTERS) return YUDI_IS_ERR_INPUT;

    if (voter == 0) {
        out->controller_base = 0x17a00000u;
        out->drv_window_base = 0x17a20000u;
        out->tcs_offset = 0xd00u;
        out->hw_config = 0;
        out->wait_mask = 3;
        out->drv_index = 2;
        out->drv_id = 2;
        out->voter_index = 0;
        out->cells[0] = 2;
        out->cells[1] = 3;
        out->cells[2] = 0;
        out->cells[3] = 2;
        out->cells[4] = 1;
        out->cells[5] = 2;
        out->cells[6] = 3;
        out->cells[7] = 0;
        out->cells[8] = 4;
        out->cells[9] = 1;
    } else {
        out->controller_base = 0xaf20000u;
        out->drv_window_base = 0xaf20000u;
        out->tcs_offset = 0x1c00u;
        out->hw_config = 0;
        out->wait_mask = 1;
        out->drv_index = 0;
        out->drv_id = 0;
        out->voter_index = 1;
        out->cells[0] = 2;
        out->cells[1] = 0;
        out->cells[2] = 0;
        out->cells[3] = 1;
        out->cells[4] = 1;
        out->cells[5] = 1;
        out->cells[6] = 3;
        out->cells[7] = 0;
        out->cells[8] = 4;
        out->cells[9] = 0;
    }
    return YUDI_IS_OK;
}

static int drv_reg_offset(uint32_t reg, uint32_t *out)
{
    int rc;

    if (!out || (reg != 0x00u && reg != 0x04u))
        return YUDI_IS_ERR_GEOMETRY;
    rc = yudi_icc_rsc_reg_offset(0, 0, YUDI_ICC_MAX_CMDS, reg, out);
    if (rc != 0 || *out >= YUDI_IS_WINDOW_SIZE)
        return YUDI_IS_ERR_GEOMETRY;
    return YUDI_IS_OK;
}

static int tcs_reg_offset(const YudiIccSamplerVoterConfig *v,
                          unsigned tcs, unsigned command, uint32_t reg,
                          uint32_t *out)
{
    int rc;

    rc = yudi_icc_rsc_reg_offset(v->tcs_offset, tcs, command, reg, out);
    if (rc != 0 || *out >= YUDI_IS_WINDOW_SIZE)
        return YUDI_IS_ERR_GEOMETRY;
    return YUDI_IS_OK;
}

static int find_group(const YudiIccRscConfig *cfg, unsigned tcs,
                      uint8_t *group, uint8_t *group_offset)
{
    unsigned type;

    for (type = 0; type < YUDI_ICC_TCS_TYPES; ++type) {
        uint32_t offset = cfg->group[type].offset;
        uint32_t count = cfg->group[type].count;

        if (count != 0 && tcs >= offset && tcs < offset + count) {
            *group = (uint8_t)type;
            *group_offset = (uint8_t)offset;
            return YUDI_IS_OK;
        }
    }
    return YUDI_IS_ERR_GEOMETRY;
}

static int preflight_voter(const YudiIccSampler *s, unsigned voter)
{
    const YudiIccSamplerVoterConfig *v = &s->config[voter];
    const YudiIccRscConfig *cfg = &s->parsed[voter];
    uint32_t off;
    unsigned tcs, slot, kind;
    unsigned total = cfg->total_tcs;

    if (v->voter_index != voter || v->drv_id > 3 ||
        v->tcs_offset >= YUDI_IS_WINDOW_SIZE ||
        (v->tcs_offset & 3u) != 0 || v->wait_mask > 7 ||
        total == 0 || total > YUDI_IS_MAX_TCS)
        return YUDI_IS_ERR_GEOMETRY;
    if (drv_reg_offset(0x00u, &off) != YUDI_IS_OK ||
        drv_reg_offset(0x04u, &off) != YUDI_IS_OK)
        return YUDI_IS_ERR_GEOMETRY;

    for (tcs = 0; tcs < total; ++tcs) {
        uint8_t group, group_offset;

        if (find_group(cfg, tcs, &group, &group_offset) != YUDI_IS_OK)
            return YUDI_IS_ERR_GEOMETRY;
        for (kind = 0; kind < SAMPLER_TCS_REGS; ++kind) {
            if (tcs_reg_offset(v, tcs, YUDI_ICC_MAX_CMDS,
                               tcs_regs[kind], &off) != YUDI_IS_OK)
                return YUDI_IS_ERR_GEOMETRY;
        }
        for (slot = 0; slot < YUDI_IS_MAX_CMDS; ++slot) {
            static const uint32_t cmd_regs[4] = {
                YUDI_RSC_CMD_MSGID,
                YUDI_RSC_CMD_ADDR,
                YUDI_RSC_CMD_DATA,
                YUDI_RSC_CMD_STATUS
            };
            unsigned field;

            for (field = 0; field < 4; ++field) {
                if (tcs_reg_offset(v, tcs, slot, cmd_regs[field], &off) !=
                    YUDI_IS_OK)
                    return YUDI_IS_ERR_GEOMETRY;
            }
        }
    }
    return YUDI_IS_OK;
}

static int voter_enabled(const YudiIccSampler *s, unsigned voter)
{
    /* A successful geometry parse always has a nonzero max_tcs. */
    return s->parsed[voter].max_tcs != 0;
}

static int preflight_round(const YudiIccSampler *s)
{
    unsigned voter;

    for (voter = 0; voter < YUDI_IS_MAX_VOTERS; ++voter) {
        int rc;

        if (!voter_enabled(s, voter)) continue;
        rc = preflight_voter(s, voter);
        if (rc != YUDI_IS_OK) return rc;
    }
    return YUDI_IS_OK;
}

int yudi_icc_sampler_init(YudiIccSampler *s,
                          const uint8_t session[YUDI_SESSION_ID_BYTES],
                          const YudiIccSamplerVoterConfig *voters,
                          unsigned voter_count, unsigned rounds,
                          const YudiIccSamplerIo *io,
                          const YudiIccSamplerSink *sink, void *sink_ctx)
{
    unsigned i;

    if (!s) return YUDI_IS_ERR_INPUT;
    clear_state(s);

    if (!session || !voters || !io || !sink ||
        !io->read_reg || !io->now_ns ||
        !sink->drv || !sink->tcs || !sink->cmd ||
        voter_count < 1 || voter_count > YUDI_IS_MAX_VOTERS ||
        rounds < 1 || rounds > YUDI_IS_ROUNDS ||
        !session_nonzero(session))
        return YUDI_IS_ERR_INPUT;

    s->io.read_reg = io->read_reg;
    s->io.now_ns = io->now_ns;
    s->io.ctx = io->ctx;
    s->sink.drv = sink->drv;
    s->sink.tcs = sink->tcs;
    s->sink.cmd = sink->cmd;
    s->sink_ctx = sink_ctx;

    for (i = 0; i < voter_count; ++i) {
        const YudiIccSamplerVoterConfig *source = &voters[i];
        YudiIccSamplerVoterConfig *destination;
        unsigned slot;
        int rc;

        slot = source->voter_index;
        if (slot >= YUDI_IS_MAX_VOTERS || voter_enabled(s, slot) ||
            (voter_count == YUDI_IS_MAX_VOTERS && slot != i))
            return YUDI_IS_ERR_GEOMETRY;
        destination = &s->config[slot];

        destination->controller_base = source->controller_base;
        destination->drv_window_base = source->drv_window_base;
        destination->tcs_offset = source->tcs_offset;
        destination->hw_config = source->hw_config;
        destination->wait_mask = source->wait_mask;
        destination->drv_index = source->drv_index;
        destination->drv_id = source->drv_id;
        destination->voter_index = source->voter_index;
        copy_cells(source->cells, destination->cells);

        rc = yudi_icc_rsc_config_parse(destination->cells, SAMPLER_CELLS,
                                       destination->drv_id,
                                       destination->hw_config,
                                       &s->parsed[slot]);
        if (rc != 0) return YUDI_IS_ERR_GEOMETRY;
    }

    s->voter_count = voter_count;
    s->rounds = rounds;
    if (preflight_round(s) != YUDI_IS_OK) {
        s->voter_count = 0;
        s->rounds = 0;
        return YUDI_IS_ERR_GEOMETRY;
    }
    return YUDI_IS_OK;
}

static int next_sequence(YudiIccSampler *s, uint32_t *seq)
{
    if (s->sequence == UINT32_MAX) return YUDI_IS_ERR_SEQUENCE;
    *seq = s->sequence + 1u;
    s->sequence = *seq;
    return YUDI_IS_OK;
}

static void note_time_status(uint8_t *current, int rc)
{
    uint8_t status;

    if (rc == 0) return;
    status = rc == YUDI_IS_TIME_UNAVAILABLE
                 ? YUDI_IS_TIME_UNAVAILABLE : YUDI_IS_TIME_ERROR;
    if (status == YUDI_IS_TIME_ERROR || *current == YUDI_IS_TIME_OK)
        *current = status;
}

static void sample_time(YudiIccSampler *s, uint64_t *timestamp,
                        uint8_t *time_status)
{
    uint64_t value = 0;
    int rc;

    rc = s->io.now_ns(s->io.ctx, &value);
    if (rc == 0) {
        *timestamp = value;
    } else {
        *timestamp = 0;
        note_time_status(time_status, rc);
    }
}

static int read_field(YudiIccSampler *s, unsigned voter, uint32_t offset,
                      uint32_t *value, uint8_t *status)
{
    int rc = s->io.read_reg(s->io.ctx, voter, offset, value);

    if (rc == 0) {
        *status = YUDI_IS_READ_OK;
        return YUDI_IS_OK;
    }
    *value = 0;
    *status = YUDI_IS_READ_ERROR;
    ++s->read_errors;
    return YUDI_IS_OK;
}

static int read_tcs_field(YudiIccSampler *s, unsigned voter, unsigned tcs,
                          unsigned command, uint32_t reg,
                          uint32_t *value, uint8_t *status)
{
    const YudiIccSamplerVoterConfig *v = &s->config[voter];
    uint32_t offset;
    int rc;

    rc = tcs_reg_offset(v, tcs, command, reg, &offset);
    if (rc != YUDI_IS_OK) return rc;
    return read_field(s, voter, offset, value, status);
}

static int read_drv_field(YudiIccSampler *s, unsigned voter, uint32_t reg,
                          uint32_t *value, uint8_t *status)
{
    uint32_t offset;
    int rc;

    rc = drv_reg_offset(reg, &offset);
    if (rc != YUDI_IS_OK) return rc;
    return read_field(s, voter, offset, value, status);
}

static int same_values(const YudiIccSamplerValues *current,
                       const YudiIccSamplerValues *previous)
{
    unsigned slot;

    if (current->control != previous->control ||
        current->status != previous->status ||
        current->enabled != previous->enabled ||
        current->wait_mask != previous->wait_mask)
        return 0;
    for (slot = 0; slot < YUDI_IS_MAX_CMDS; ++slot) {
        if (current->msgid[slot] != previous->msgid[slot] ||
            current->addr[slot] != previous->addr[slot] ||
            current->data[slot] != previous->data[slot] ||
            current->cmd_status[slot] != previous->cmd_status[slot])
            return 0;
    }
    return 1;
}

static int sample_drv(YudiIccSampler *s, unsigned voter, unsigned round,
                      uint32_t drv_seq)
{
    YudiIccSamplerDrvRecord rec;
    int rc;

    rec.seq = drv_seq;
    rec.drv_seq = drv_seq;
    rec.irq_enable = 0;
    rec.irq_status = 0;
    rec.voter = (uint8_t)voter;
    rec.round = (uint8_t)round;
    rec.start_ns = 0;
    rec.end_ns = 0;
    rec.time_status = YUDI_IS_TIME_OK;
    rec.irq_enable_status = YUDI_IS_READ_NOT_READ;
    rec.irq_status_status = YUDI_IS_READ_NOT_READ;

    sample_time(s, &rec.start_ns, &rec.time_status);
    rc = read_drv_field(s, voter, 0x00u, &rec.irq_enable,
                        &rec.irq_enable_status);
    if (rc != YUDI_IS_OK) return rc;
    rc = read_drv_field(s, voter, 0x04u, &rec.irq_status,
                        &rec.irq_status_status);
    if (rc != YUDI_IS_OK) return rc;
    sample_time(s, &rec.end_ns, &rec.time_status);

    rc = s->sink.drv(s->sink_ctx, &rec);
    if (rc != 0) return YUDI_IS_ERR_SINK;
    ++s->drv_records;
    return YUDI_IS_OK;
}

static int sample_tcs(YudiIccSampler *s, unsigned voter, unsigned round,
                      unsigned tcs, uint32_t drv_seq, uint32_t tcs_seq)
{
    static const uint32_t command_regs[4] = {
        YUDI_RSC_CMD_MSGID,
        YUDI_RSC_CMD_ADDR,
        YUDI_RSC_CMD_DATA,
        YUDI_RSC_CMD_STATUS
    };
    YudiIccSamplerValues *values =
        &s->values[voter][round & 1u][tcs];
    uint8_t msgid_status[YUDI_IS_MAX_CMDS];
    uint8_t addr_status[YUDI_IS_MAX_CMDS];
    uint8_t data_status[YUDI_IS_MAX_CMDS];
    uint8_t cmd_status_read[YUDI_IS_MAX_CMDS];
    YudiIccSamplerTcsRecord rec;
    uint32_t complete_mask = 0;
    uint32_t cmd_status_ok_mask = 0;
    uint8_t current_complete = 1;
    uint8_t group = 0, group_offset = 0;
    unsigned previous = (round - 1u) & 1u;
    unsigned slot, kind;
    int rc;

    s->valid[voter][round & 1u][tcs] = 0;
    s->complete[voter][round & 1u][tcs] = 0;

    rec.seq = tcs_seq;
    rec.drv_seq = drv_seq;
    rec.complete_mask = 0;
    rec.cmd_status_ok_mask = 0;
    rec.control = 0;
    rec.status = 0;
    rec.enabled = 0;
    rec.wait_mask = 0;
    rec.start_ns = 0;
    rec.end_ns = 0;
    rec.voter = (uint8_t)voter;
    rec.round = (uint8_t)round;
    rec.tcs = (uint8_t)tcs;
    rec.group = 0;
    rec.group_offset = 0;
    rec.freshness = YUDI_IS_FRESH_INCOMPLETE;
    rec.time_status = YUDI_IS_TIME_OK;
    rec.control_status = YUDI_IS_READ_NOT_READ;
    rec.status_status = YUDI_IS_READ_NOT_READ;
    rec.enabled_status = YUDI_IS_READ_NOT_READ;
    rec.wait_status = YUDI_IS_READ_NOT_READ;

    rc = find_group(&s->parsed[voter], tcs, &group, &group_offset);
    if (rc != YUDI_IS_OK) return rc;
    rec.group = group;
    rec.group_offset = group_offset;

    sample_time(s, &rec.start_ns, &rec.time_status);

    for (kind = 0; kind < SAMPLER_TCS_REGS; ++kind) {
        uint32_t *word;
        uint8_t *status;

        if (kind == 0) {
            word = &values->control;
            status = &rec.control_status;
        } else if (kind == 1) {
            word = &values->status;
            status = &rec.status_status;
        } else if (kind == 2) {
            word = &values->enabled;
            status = &rec.enabled_status;
        } else {
            word = &values->wait_mask;
            status = &rec.wait_status;
        }
        rc = read_tcs_field(s, voter, tcs, YUDI_ICC_MAX_CMDS,
                            tcs_regs[kind], word, status);
        if (rc != YUDI_IS_OK) return rc;
        if (*status != YUDI_IS_READ_OK) current_complete = 0;
    }

    for (slot = 0; slot < YUDI_IS_MAX_CMDS; ++slot) {
        rc = read_tcs_field(s, voter, tcs, slot, command_regs[0],
                            &values->msgid[slot], &msgid_status[slot]);
        if (rc != YUDI_IS_OK) return rc;
        rc = read_tcs_field(s, voter, tcs, slot, command_regs[1],
                            &values->addr[slot], &addr_status[slot]);
        if (rc != YUDI_IS_OK) return rc;
        rc = read_tcs_field(s, voter, tcs, slot, command_regs[2],
                            &values->data[slot], &data_status[slot]);
        if (rc != YUDI_IS_OK) return rc;
        rc = read_tcs_field(s, voter, tcs, slot, command_regs[3],
                            &values->cmd_status[slot],
                            &cmd_status_read[slot]);
        if (rc != YUDI_IS_OK) return rc;

        if (msgid_status[slot] != YUDI_IS_READ_OK ||
            addr_status[slot] != YUDI_IS_READ_OK ||
            data_status[slot] != YUDI_IS_READ_OK ||
            cmd_status_read[slot] != YUDI_IS_READ_OK)
            current_complete = 0;
        if (cmd_status_read[slot] == YUDI_IS_READ_OK) {
            cmd_status_ok_mask |= 1u << slot;
            if ((values->cmd_status[slot] &
                 YUDI_RSC_CMD_STATUS_COMPLETE) != 0)
                complete_mask |= 1u << slot;
        }
    }

    /* The end timestamp follows all 68 TCS/command reads, before event output
     * and classification. Time failures never affect freshness completeness. */
    sample_time(s, &rec.end_ns, &rec.time_status);

    rec.control = values->control;
    rec.status = values->status;
    rec.enabled = values->enabled;
    rec.wait_mask = values->wait_mask;
    rec.complete_mask = complete_mask;
    rec.cmd_status_ok_mask = cmd_status_ok_mask;
    s->valid[voter][round & 1u][tcs] = 1;
    s->complete[voter][round & 1u][tcs] = current_complete;

    if (!current_complete) {
        rec.freshness = YUDI_IS_FRESH_INCOMPLETE;
    } else if (round == 0) {
        rec.freshness = YUDI_IS_FRESH_BASELINE;
    } else if (!s->valid[voter][previous][tcs] ||
               !s->complete[voter][previous][tcs]) {
        rec.freshness = YUDI_IS_FRESH_INCOMPLETE;
    } else if (!same_values(values,
                            &s->values[voter][previous][tcs])) {
        rec.freshness = YUDI_IS_FRESH_CHANGED;
    } else {
        rec.freshness = YUDI_IS_FRESH_STABLE;
    }

    rc = s->sink.tcs(s->sink_ctx, &rec);
    if (rc != 0) return YUDI_IS_ERR_SINK;
    ++s->tcs_records;

    for (slot = 0; slot < YUDI_IS_MAX_CMDS; ++slot) {
        YudiIccSamplerCmdRecord cmd;

        cmd.seq = tcs_seq;
        cmd.drv_seq = drv_seq;
        cmd.msgid = values->msgid[slot];
        cmd.addr = values->addr[slot];
        cmd.data = values->data[slot];
        cmd.cmd_status = values->cmd_status[slot];
        cmd.voter = (uint8_t)voter;
        cmd.round = (uint8_t)round;
        cmd.tcs = (uint8_t)tcs;
        cmd.slot = (uint8_t)slot;
        cmd.msgid_status = msgid_status[slot];
        cmd.addr_status = addr_status[slot];
        cmd.data_status = data_status[slot];
        cmd.cmd_status_read = cmd_status_read[slot];

        rc = s->sink.cmd(s->sink_ctx, &cmd);
        if (rc != 0) return YUDI_IS_ERR_SINK;
        ++s->cmd_records;
    }
    return YUDI_IS_OK;
}

int yudi_icc_sampler_round(YudiIccSampler *s, unsigned round)
{
    unsigned voter;
    int rc;

    if (!s) return YUDI_IS_ERR_INPUT;
    if (round != s->next_round || round >= s->rounds)
        return YUDI_IS_ERR_STATE;

    /* Validate every actual offset before allocating even the first DRV seq. */
    rc = preflight_round(s);
    if (rc != YUDI_IS_OK) return rc;

    for (voter = 0; voter < YUDI_IS_MAX_VOTERS; ++voter) {
        uint32_t drv_seq = 0;
        unsigned tcs;
        unsigned total;

        if (!voter_enabled(s, voter)) continue;
        total = s->parsed[voter].total_tcs;
        rc = next_sequence(s, &drv_seq);
        if (rc != YUDI_IS_OK) return rc;
        rc = sample_drv(s, voter, round, drv_seq);
        if (rc != YUDI_IS_OK) return rc;

        for (tcs = 0; tcs < total; ++tcs) {
            uint32_t tcs_seq = 0;

            rc = next_sequence(s, &tcs_seq);
            if (rc != YUDI_IS_OK) return rc;
            rc = sample_tcs(s, voter, round, tcs, drv_seq, tcs_seq);
            if (rc != YUDI_IS_OK) return rc;
        }
    }

    ++s->next_round;
    return YUDI_IS_OK;
}
