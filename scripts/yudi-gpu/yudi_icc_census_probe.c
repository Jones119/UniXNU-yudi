/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_census_probe.h"

#include <stddef.h>

static void zero(void *p, unsigned n)
{
    unsigned char *b = (unsigned char *)p;
    for (unsigned i = 0; i < n; ++i) b[i] = 0;
}

static uint32_t next_sequence(YudiIccCensusProbe *p)
{
    uint32_t seq = yudi_icc_census_probe_next_sequence(p);
    if (!seq) p->seq_overflow = 1;
    return seq;
}

static int read_value(const YudiIccCensusProbeIo *io, uint32_t offset,
                      uint32_t *value, uint8_t *status)
{
    *value = 0;
    *status = YUDI_IS_READ_NOT_READ;
    if (!io->read_reg || io->read_reg(io->ctx, offset, value) != 0) {
        *status = YUDI_IS_READ_ERROR;
        return YUDI_ICP_ERR_READ;
    }
    *status = YUDI_IS_READ_OK;
    return YUDI_ICP_OK;
}

void yudi_icc_census_probe_init(YudiIccCensusProbe *p)
{
    if (!p) return;
    zero(p, sizeof(*p));
}

uint32_t yudi_icc_census_probe_next_sequence(YudiIccCensusProbe *p)
{
    if (!p || p->next_sequence == UINT32_MAX) return 0;
    return ++p->next_sequence;
}

static unsigned tcs_read_errors(const YudiIccCensusProbeTcs *tr)
{
    return (tr->control_status != YUDI_IS_READ_OK) +
           (tr->status_status != YUDI_IS_READ_OK) +
           (tr->enabled_status != YUDI_IS_READ_OK) +
           (tr->wait_status != YUDI_IS_READ_OK);
}

static unsigned cmd_read_errors(const YudiIccCensusProbeCmd *cr)
{
    return (cr->msgid_status != YUDI_IS_READ_OK) +
           (cr->addr_status != YUDI_IS_READ_OK) +
           (cr->data_status != YUDI_IS_READ_OK) +
           (cr->cmd_status_read != YUDI_IS_READ_OK);
}

int yudi_icc_census_probe_run(YudiIccCensusProbe *p,
                               const YudiIccCensusProbeIo *io,
                               const YudiIccCensusProbeSink *sink,
                               void *sink_ctx, uint32_t hw_config)
{
    uint32_t tcs;
    int rc;

    if (!p || !io || !sink || !sink->tcs || !sink->cmd)
        return YUDI_ICP_ERR_INPUT;
    rc = yudi_icc_sampler_voter_config(0, &p->config);
    if (rc != YUDI_IS_OK) return YUDI_ICP_ERR_INPUT;
    rc = yudi_icc_rsc_config_parse(p->config.cells, 10, p->config.drv_id,
                                   hw_config, &p->parsed);
    if (rc != 0 || p->parsed.total_tcs != 8 ||
        p->parsed.max_tcs < p->parsed.total_tcs ||
        p->parsed.max_tcs > YUDI_IS_MAX_TCS)
        return YUDI_ICP_ERR_GEOMETRY;

    for (tcs = 0; tcs < p->parsed.total_tcs; ++tcs) {
        YudiIccCensusProbeTcs tr;
        uint32_t base = p->config.tcs_offset + tcs * YUDI_RSC_TCS_STRIDE;
        uint32_t complete_mask = 0, ok_mask = 0;
        unsigned slot, emitted_cmds = 0;
        int tcs_read_ok, cmd_read_failed = 0;

        zero(&tr, sizeof(tr));
        tr.control_status = tr.status_status = YUDI_IS_READ_NOT_READ;
        tr.enabled_status = tr.wait_status = YUDI_IS_READ_NOT_READ;
        tr.seq = next_sequence(p);
        tr.tcs = tcs;
        if (!tr.seq) return YUDI_ICP_ERR_INPUT;

        if (read_value(io, base + YUDI_RSC_CONTROL, &tr.control,
                       &tr.control_status) != 0)
            p->read_failed = 1;
        if (!p->read_failed &&
            read_value(io, base + YUDI_RSC_STATUS, &tr.status,
                       &tr.status_status) != 0)
            p->read_failed = 1;
        if (!p->read_failed &&
            read_value(io, base + YUDI_RSC_CMD_ENABLE, &tr.enabled,
                       &tr.enabled_status) != 0)
            p->read_failed = 1;
        if (!p->read_failed &&
            read_value(io, base + YUDI_RSC_WAIT_COMPLETE, &tr.wait_mask,
                       &tr.wait_status) != 0)
            p->read_failed = 1;
        p->read_errors += tcs_read_errors(&tr);
        tcs_read_ok = tcs_read_errors(&tr) == 0;

        /* If a TCS header read failed, do not issue further reads. Emit the
         * failed TCS record with masks invalid and no fabricated commands. */
        if (tcs_read_ok) {
            for (slot = 0; slot < YUDI_ICP_SLOTS; ++slot) {
                YudiIccCensusProbeCmd *cr = &p->commands[slot];
                uint32_t cmd = base + YUDI_RSC_CMD_STRIDE * slot;

                zero(cr, sizeof(*cr));
                cr->msgid_status = cr->addr_status = YUDI_IS_READ_NOT_READ;
                cr->data_status = cr->cmd_status_read = YUDI_IS_READ_NOT_READ;
                cr->seq = next_sequence(p);
                cr->tcs = tcs;
                cr->slot = slot;
                if (!cr->seq) return YUDI_ICP_ERR_INPUT;

                if (read_value(io, cmd + YUDI_RSC_CMD_MSGID, &cr->msgid,
                               &cr->msgid_status) != 0)
                    cmd_read_failed = 1;
                if (!cmd_read_failed &&
                    read_value(io, cmd + YUDI_RSC_CMD_ADDR, &cr->addr,
                               &cr->addr_status) != 0)
                    cmd_read_failed = 1;
                if (!cmd_read_failed &&
                    read_value(io, cmd + YUDI_RSC_CMD_DATA, &cr->data,
                               &cr->data_status) != 0)
                    cmd_read_failed = 1;
                if (!cmd_read_failed &&
                    read_value(io, cmd + YUDI_RSC_CMD_STATUS, &cr->cmd_status,
                               &cr->cmd_status_read) != 0)
                    cmd_read_failed = 1;
                p->read_errors += cmd_read_errors(cr);
                ++emitted_cmds;
                if (cr->cmd_status_read == YUDI_IS_READ_OK) {
                    if (cr->cmd_status & (1u << 16))
                        complete_mask |= 1u << slot;
                    if (cr->cmd_status & 1u)
                        ok_mask |= 1u << slot;
                }
                if (cmd_read_failed) {
                    p->read_failed = 1;
                    break;
                }
            }
        }

        /* Partial or failed coverage never exposes partial masks as valid. */
        if (tcs_read_ok && !cmd_read_failed && emitted_cmds == YUDI_ICP_SLOTS) {
            tr.complete_mask = complete_mask;
            tr.cmd_status_ok_mask = ok_mask;
            tr.masks_valid = 1;
        } else {
            tr.complete_mask = 0;
            tr.cmd_status_ok_mask = 0;
            tr.masks_valid = 0;
        }
        if (sink->tcs(sink_ctx, &tr) != 0)
            return YUDI_ICP_ERR_INPUT;
        ++p->tcs_records;
        for (slot = 0; slot < emitted_cmds; ++slot) {
            if (sink->cmd(sink_ctx, &p->commands[slot]) != 0)
                return YUDI_ICP_ERR_INPUT;
            ++p->cmd_records;
        }
        if (p->read_failed) break;
    }

    if (sink->summary) {
        YudiIccCensusProbeSummary sum;
        zero(&sum, sizeof(sum));
        sum.seq = next_sequence(p);
        sum.rc = p->read_errors ? YUDI_ICP_ERR_READ : YUDI_ICP_OK;
        sum.tcs_records = p->tcs_records;
        sum.cmd_records = p->cmd_records;
        sum.read_errors = p->read_errors;
        sum.seq_overflow = p->seq_overflow;
        if (!sum.seq) return YUDI_ICP_ERR_INPUT;
        if (sink->summary(sink_ctx, &sum) != 0)
            return YUDI_ICP_ERR_INPUT;
    }
    if (p->seq_overflow) return YUDI_ICP_ERR_INPUT;
    return p->read_errors ? YUDI_ICP_ERR_READ : YUDI_ICP_OK;
}
