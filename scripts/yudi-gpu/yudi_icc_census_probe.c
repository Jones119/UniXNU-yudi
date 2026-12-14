/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_census_probe.h"

#include <stddef.h>

static void zero(void *p, unsigned n)
{
    unsigned char *b = (unsigned char *)p;
    for (unsigned i = 0; i < n; ++i) b[i] = 0;
}

static uint32_t next_sequence(YudiIccCensusProbe *p,
                              const YudiIccCensusProbeIo *io)
{
    if (io->next_seq) return io->next_seq(io->ctx);
    return yudi_icc_census_probe_next_sequence(p);
}

static int read_value(const YudiIccCensusProbeIo *io, uint32_t offset,
                      uint32_t *value, uint8_t *status)
{
    *value = 0;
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
    if (rc != 0 || !p->parsed.total_tcs ||
        p->parsed.total_tcs > YUDI_IS_MAX_TCS)
        return YUDI_ICP_ERR_GEOMETRY;

    for (tcs = 0; tcs < p->parsed.total_tcs; ++tcs) {
        YudiIccCensusProbeTcs tr;
        uint32_t base = p->config.tcs_offset + tcs * YUDI_RSC_TCS_STRIDE;
        uint32_t complete_mask = 0, ok_mask = 0;
        unsigned slot;

        zero(&tr, sizeof(tr));
        tr.seq = next_sequence(p, io);
        tr.tcs = tcs;
        if (!tr.seq) return YUDI_ICP_ERR_INPUT;
        rc = read_value(io, base + YUDI_RSC_CONTROL, &tr.control,
                        &tr.control_status);
        if (rc) ++p->read_errors;
        rc = read_value(io, base + YUDI_RSC_STATUS, &tr.status,
                        &tr.status_status);
        if (rc) ++p->read_errors;
        rc = read_value(io, base + YUDI_RSC_CMD_ENABLE, &tr.enabled,
                        &tr.enabled_status);
        if (rc) ++p->read_errors;
        rc = read_value(io, base + YUDI_RSC_WAIT_COMPLETE, &tr.wait_mask,
                        &tr.wait_status);
        if (rc) ++p->read_errors;

        for (slot = 0; slot < YUDI_ICP_SLOTS; ++slot) {
            YudiIccCensusProbeCmd *cr = &p->commands[slot];
            uint32_t cmd = base + YUDI_RSC_CMD_STRIDE * slot;

            zero(cr, sizeof(*cr));
            cr->seq = next_sequence(p, io);
            cr->tcs = tcs;
            cr->slot = slot;
            if (!cr->seq) return YUDI_ICP_ERR_INPUT;
            rc = read_value(io, cmd + YUDI_RSC_CMD_MSGID, &cr->msgid,
                            &cr->msgid_status);
            if (rc) ++p->read_errors;
            rc = read_value(io, cmd + YUDI_RSC_CMD_ADDR, &cr->addr,
                            &cr->addr_status);
            if (rc) ++p->read_errors;
            rc = read_value(io, cmd + YUDI_RSC_CMD_DATA, &cr->data,
                            &cr->data_status);
            if (rc) ++p->read_errors;
            rc = read_value(io, cmd + YUDI_RSC_CMD_STATUS, &cr->cmd_status,
                            &cr->cmd_status_read);
            if (rc) ++p->read_errors;
            if (cr->cmd_status_read == YUDI_IS_READ_OK) {
                if (cr->cmd_status & (1u << 16))
                    complete_mask |= 1u << slot;
                if (cr->cmd_status & 1u)
                    ok_mask |= 1u << slot;
            }
        }
        if (tr.control_status == YUDI_IS_READ_OK &&
            tr.status_status == YUDI_IS_READ_OK &&
            tr.enabled_status == YUDI_IS_READ_OK &&
            tr.wait_status == YUDI_IS_READ_OK) {
            tr.complete_mask = complete_mask;
            tr.cmd_status_ok_mask = ok_mask;
            tr.masks_valid = 1;
        }
        if (sink->tcs(sink_ctx, &tr) != 0)
            return YUDI_ICP_ERR_INPUT;
        ++p->tcs_records;
        for (slot = 0; slot < YUDI_ICP_SLOTS; ++slot) {
            if (sink->cmd(sink_ctx, &p->commands[slot]) != 0)
                return YUDI_ICP_ERR_INPUT;
            ++p->cmd_records;
        }
    }

    if (sink->summary) {
        YudiIccCensusProbeSummary sum;
        zero(&sum, sizeof(sum));
        sum.seq = next_sequence(p, io);
        sum.rc = p->read_errors ? YUDI_ICP_ERR_READ : YUDI_ICP_OK;
        sum.tcs_records = p->tcs_records;
        sum.cmd_records = p->cmd_records;
        sum.read_errors = p->read_errors;
        if (!sum.seq) return YUDI_ICP_ERR_INPUT;
        if (sink->summary(sink_ctx, &sum) != 0)
            return YUDI_ICP_ERR_INPUT;
    }
    return p->read_errors ? YUDI_ICP_ERR_READ : YUDI_ICP_OK;
}
