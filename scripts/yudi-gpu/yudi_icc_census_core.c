/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_census_core.h"

static void core_zero(void *destination, unsigned bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static int session_is_zero(const uint8_t session[16])
{
    unsigned combined = 0;
    for (unsigned i = 0; i < 16; ++i) combined |= session[i];
    return combined == 0;
}

static void fill_geometry(YudiIccCensusCoreGeometry *g,
                          const YudiRpmhPlatformDesc *desc)
{
    if (!desc) return;
    g->seq = 0u;
    g->controller_base = desc->controller_base;
    g->drv_window_base = desc->drv_window_base;
    g->window_size = desc->window_size;
    g->drv_base = desc->drv_base;
    g->drv_id = desc->drv_id;
    g->tcs_offset = desc->tcs_offset;
    g->wait_mask = desc->wait_mask;
    g->rsc_domain = desc->rsc_domain;
    g->voter_index = desc->voter_index;
}

static void summary_fixed_fields(YudiIccCensusCoreSummary *s,
                                 const uint8_t boot_session[16])
{
    core_zero(s, sizeof(*s));
    for (unsigned i = 0; i < 16; ++i) s->boot_session[i] = boot_session[i];
    s->bound = session_is_zero(boot_session) ? 0u : 1u;
    s->geometry.hw_read_status = YUDI_IS_READ_NOT_READ;
    s->floor_bound = 0u;
    s->unknown_writers = YUDI_ICC_CENSUS_UNKNOWN;
    s->ownership = 0u;
    s->rsc_generation_valid = 0u;
    s->rsc_generation = 0u;
    s->unified_lock = 0u;
    s->cross_voter_order = 0u;
    s->all_writers_current = 0u;
    s->unknown_writers_absent = 0u;
    s->floor_evidence = YUDI_ICC_CENSUS_NOT_ATTEMPTED;
    s->floor_source_ready = 0u;
    s->commit_eligible = 0u;
    s->send_allowed = 0u;
    s->real_ddr_commit = 0u;
    s->absolute_commit_allowed = 0u;
    s->read_only = 1u;
    s->display_visited = 0u;
    s->write_operations = 0u;
}

static uint32_t next_sequence(YudiIccCensusCore *core)
{
    uint32_t seq = yudi_icc_census_core_next_sequence(core);
    if (!seq) core->seq_overflow = 1u;
    return seq;
}

static int emit_geometry(YudiIccCensusCore *core,
                         const YudiIccCensusCoreSink *sink, void *sink_ctx,
                         YudiIccCensusCoreGeometry *geometry)
{
    uint32_t seq;
    if (!sink || !sink->geometry) return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    seq = next_sequence(core);
    if (!seq) return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    geometry->seq = seq;
    if (sink->geometry(sink_ctx, geometry) != 0)
        return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    return YUDI_ICC_CENSUS_CORE_OK;
}

static int emit_summary(YudiIccCensusCore *core,
                        const YudiIccCensusCoreSink *sink, void *sink_ctx,
                        YudiIccCensusCoreSummary *summary, int rc)
{
    uint32_t seq;
    summary->rc = rc;
    summary->tcs_records = core->tcs_records;
    summary->cmd_records = core->cmd_records;
    summary->read_errors = core->read_errors;
    summary->timeout_reads = core->timeout_reads;
    summary->partial_reads = core->partial_reads;
    summary->io_reads = core->io_reads;
    summary->write_requests_blocked = core->write_requests_blocked;
    summary->seq_overflow = core->seq_overflow;
    if (!sink || !sink->summary) return rc;
    seq = next_sequence(core);
    if (!seq) return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    summary->seq = seq;
    if (sink->summary(sink_ctx, summary) != 0)
        return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    return rc;
}

static unsigned tcs_read_errors(const YudiIccCensusCoreTcs *record)
{
    return (record->control_status != YUDI_IS_READ_OK) +
           (record->status_status != YUDI_IS_READ_OK) +
           (record->enabled_status != YUDI_IS_READ_OK) +
           (record->wait_status != YUDI_IS_READ_OK);
}

static unsigned cmd_read_errors(const YudiIccCensusCoreCmd *record)
{
    return (record->msgid_status != YUDI_IS_READ_OK) +
           (record->addr_status != YUDI_IS_READ_OK) +
           (record->data_status != YUDI_IS_READ_OK) +
           (record->cmd_status_read != YUDI_IS_READ_OK);
}

static int core_read(YudiIccCensusCore *core,
                     const YudiRpmhPlatformOps *ops,
                     const YudiRpmhPlatformDesc *desc, uint32_t offset,
                     uint32_t *value, uint8_t *status, int *raw_rc)
{
    uint32_t observed = 0;
    int rc;
    *value = 0u;
    *status = YUDI_IS_READ_NOT_READ;
    if (raw_rc) *raw_rc = 0;
    rc = yudi_rpmh_platform_read32(ops, desc, offset, &observed);
    if (rc == YUDI_RPMH_PLATFORM_OK) {
        *value = observed;
        *status = YUDI_IS_READ_OK;
        return 0;
    }
    *status = YUDI_IS_READ_ERROR;
    if (raw_rc) *raw_rc = rc;
    if (rc == YUDI_RPMH_PLATFORM_ERR_TIMEOUT) ++core->timeout_reads;
    else if (rc == YUDI_RPMH_PLATFORM_ERR_PARTIAL) ++core->partial_reads;
    else ++core->io_reads;
    return -1;
}

void yudi_icc_census_core_init(YudiIccCensusCore *core)
{
    if (!core) return;
    core_zero(core, sizeof(*core));
}

uint32_t yudi_icc_census_core_next_sequence(YudiIccCensusCore *core)
{
    if (!core || core->next_sequence == UINT32_MAX) return 0u;
    return ++core->next_sequence;
}

int yudi_icc_census_core_write_blocked(YudiIccCensusCore *core,
                                       const YudiRpmhPlatformOps *ops,
                                       const YudiRpmhPlatformDesc *desc,
                                       uint32_t offset, uint32_t value)
{
    if (!core) return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    ++core->write_requests_blocked;
    (void)yudi_rpmh_platform_write32_blocked(ops, desc, offset, value);
    return YUDI_ICC_CENSUS_CORE_ERR_BLOCKED;
}

static int validate_run_geometry(const YudiRpmhPlatformDesc *desc)
{
    if (desc->rsc_domain != YUDI_ICC_CENSUS_RSC_APPS ||
        desc->voter_index != 0u)
        return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;
    /* Existing stage40 stock-apps descriptor profile: exactly eight TCS,
     * numbered 0..7 in order. This is known before HW_CONFIG and fails
     * pre-geometry (summary only, no MMIO read). */
    if (desc->tcs_count != YUDI_ICC_CENSUS_CORE_PROFILE_TCS)
        return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;
    for (uint32_t i = 0; i < desc->tcs_count; ++i)
        if (desc->tcs_ids[i] != i)
            return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;
    return YUDI_ICC_CENSUS_CORE_OK;
}

static int validate_parsed_profile(const YudiIccRscConfig *parsed)
{
    /* Existing stage40 stock-apps HW_CONFIG profile: total_tcs=8 and
     * 8 <= max_tcs <= 16 (parser already requires max_tcs >= total). */
    if (parsed->total_tcs != YUDI_ICC_CENSUS_CORE_PROFILE_TCS ||
        parsed->max_tcs < parsed->total_tcs ||
        parsed->max_tcs > YUDI_IS_MAX_TCS)
        return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;
    return YUDI_ICC_CENSUS_CORE_OK;
}

int yudi_icc_census_core_run(YudiIccCensusCore *core,
                             const YudiRpmhPlatformOps *ops,
                             const YudiRpmhPlatformDesc *desc,
                             const uint8_t boot_session[16],
                             const YudiIccCensusCoreSink *sink,
                             void *sink_ctx)
{
    YudiIccCensusCoreSummary summary;
    YudiIccRscConfig parsed;
    uint32_t slave_count = 0, entry_count = 0, bcm_count = 0;
    int rc;

    if (!core || !sink || !sink->geometry || !sink->tcs || !sink->cmd ||
        !sink->summary || !boot_session)
        return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
    core->tcs_records = 0u;
    core->cmd_records = 0u;
    core->read_errors = 0u;
    core->timeout_reads = 0u;
    core->partial_reads = 0u;
    core->io_reads = 0u;
    core->seq_overflow = 0u;
    core->read_failed = 0u;
    summary_fixed_fields(&summary, boot_session);
    fill_geometry(&summary.geometry, desc);

    if (session_is_zero(boot_session))
        return emit_summary(core, sink, sink_ctx, &summary,
                            YUDI_ICC_CENSUS_CORE_ERR_INPUT);

    rc = yudi_rpmh_platform_validate_ops(ops);
    if (rc != YUDI_RPMH_PLATFORM_OK)
        return emit_summary(core, sink, sink_ctx, &summary,
                            YUDI_ICC_CENSUS_CORE_ERR_INPUT);
    rc = yudi_rpmh_platform_validate_desc(desc);
    if (rc != YUDI_RPMH_PLATFORM_OK) {
        int mapped = (rc == YUDI_RPMH_PLATFORM_ERR_INPUT)
                         ? YUDI_ICC_CENSUS_CORE_ERR_INPUT
                         : YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;
        return emit_summary(core, sink, sink_ctx, &summary, mapped);
    }
    rc = validate_run_geometry(desc);
    if (rc != YUDI_ICC_CENSUS_CORE_OK)
        return emit_summary(core, sink, sink_ctx, &summary, rc);

    rc = yudi_rpmh_platform_cmd_db_summary(desc->cmd_db_bytes,
                                           desc->cmd_db_len, &slave_count,
                                           &entry_count, &bcm_count);
    summary.cmd_db_rc = rc;
    if (rc != YUDI_RPMH_PLATFORM_OK) {
        summary.cmd_db_valid = 0u;
        return emit_summary(core, sink, sink_ctx, &summary,
                            YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    }
    summary.cmd_db_valid = 1u;
    summary.cmd_db_slaves = slave_count;
    summary.cmd_db_entries = entry_count;
    summary.cmd_db_bcm_entries = bcm_count;

    rc = core_read(core, ops, desc, desc->hw_config_offset,
                   &summary.geometry.hw_config,
                   &summary.geometry.hw_read_status,
                   &summary.geometry.hw_read_rc);
    if (rc != 0) {
        ++core->read_errors;
        summary.geometry.cfg_attempted = 0u;
        summary.geometry.cfg_rc = YUDI_ICC_CENSUS_CORE_ERR_READ;
        core->read_failed = 1u;
        rc = emit_geometry(core, sink, sink_ctx, &summary.geometry);
        if (rc != YUDI_ICC_CENSUS_CORE_OK) return rc;
        return emit_summary(core, sink, sink_ctx, &summary,
                            YUDI_ICC_CENSUS_CORE_ERR_READ);
    }
    summary.geometry.cfg_attempted = 1u;
    core_zero(&parsed, sizeof(parsed));
    summary.geometry.cfg_rc =
        yudi_icc_rsc_config_parse(desc->cells, desc->cells_count,
                                  desc->drv_id, summary.geometry.hw_config,
                                  &parsed);
    summary.geometry.max_tcs = parsed.max_tcs;
    summary.geometry.total_tcs = parsed.total_tcs;
    rc = emit_geometry(core, sink, sink_ctx, &summary.geometry);
    if (rc != YUDI_ICC_CENSUS_CORE_OK) return rc;
    if (summary.geometry.cfg_rc != 0)
        return emit_summary(core, sink, sink_ctx, &summary,
                            YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
    rc = validate_parsed_profile(&parsed);
    if (rc != YUDI_ICC_CENSUS_CORE_OK)
        return emit_summary(core, sink, sink_ctx, &summary, rc);

    for (uint32_t i = 0; i < desc->tcs_count; ++i) {
        uint32_t tcs_base = 0;
        YudiIccCensusCoreTcs tr;
        YudiIccCensusCoreCmd commands[YUDI_ICC_CENSUS_CORE_SLOTS];
        uint32_t complete_mask = 0u, ok_mask = 0u;
        unsigned emitted_cmds = 0u;
        int tcs_read_ok, cmd_read_failed = 0;

        rc = yudi_rpmh_platform_tcs_base(desc, desc->tcs_ids[i], &tcs_base);
        if (rc != YUDI_RPMH_PLATFORM_OK)
            return emit_summary(core, sink, sink_ctx, &summary,
                                YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);
        core_zero(&tr, sizeof(tr));
        tr.control_status = tr.status_status = YUDI_IS_READ_NOT_READ;
        tr.enabled_status = tr.wait_status = YUDI_IS_READ_NOT_READ;
        tr.seq = next_sequence(core);
        tr.tcs = desc->tcs_ids[i];
        if (!tr.seq) return YUDI_ICC_CENSUS_CORE_ERR_INPUT;

        if (core_read(core, ops, desc, tcs_base + YUDI_RSC_CONTROL,
                      &tr.control, &tr.control_status, 0) != 0)
            core->read_failed = 1u;
        if (!core->read_failed &&
            core_read(core, ops, desc, tcs_base + YUDI_RSC_STATUS,
                      &tr.status, &tr.status_status, 0) != 0)
            core->read_failed = 1u;
        if (!core->read_failed &&
            core_read(core, ops, desc, tcs_base + YUDI_RSC_CMD_ENABLE,
                      &tr.enabled, &tr.enabled_status, 0) != 0)
            core->read_failed = 1u;
        if (!core->read_failed &&
            core_read(core, ops, desc, tcs_base + YUDI_RSC_WAIT_COMPLETE,
                      &tr.wait_mask, &tr.wait_status, 0) != 0)
            core->read_failed = 1u;
        core->read_errors += tcs_read_errors(&tr);
        tcs_read_ok = tcs_read_errors(&tr) == 0;

        if (tcs_read_ok) {
            for (uint32_t slot = 0; slot < YUDI_ICC_CENSUS_CORE_SLOTS;
                 ++slot) {
                YudiIccCensusCoreCmd *cr = &commands[slot];
                uint32_t cmd = tcs_base + YUDI_RSC_CMD_STRIDE * slot;

                core_zero(cr, sizeof(*cr));
                cr->msgid_status = cr->addr_status = YUDI_IS_READ_NOT_READ;
                cr->data_status = cr->cmd_status_read = YUDI_IS_READ_NOT_READ;
                cr->seq = next_sequence(core);
                cr->tcs = desc->tcs_ids[i];
                cr->slot = slot;
                if (!cr->seq)
                    return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
                if (core_read(core, ops, desc, cmd + YUDI_RSC_CMD_MSGID,
                              &cr->msgid, &cr->msgid_status, 0) != 0)
                    cmd_read_failed = 1;
                if (!cmd_read_failed &&
                    core_read(core, ops, desc, cmd + YUDI_RSC_CMD_ADDR,
                              &cr->addr, &cr->addr_status, 0) != 0)
                    cmd_read_failed = 1;
                if (!cmd_read_failed &&
                    core_read(core, ops, desc, cmd + YUDI_RSC_CMD_DATA,
                              &cr->data, &cr->data_status, 0) != 0)
                    cmd_read_failed = 1;
                if (!cmd_read_failed &&
                    core_read(core, ops, desc, cmd + YUDI_RSC_CMD_STATUS,
                              &cr->cmd_status, &cr->cmd_status_read,
                              0) != 0)
                    cmd_read_failed = 1;
                core->read_errors += cmd_read_errors(cr);
                ++emitted_cmds;
                if (cr->cmd_status_read == YUDI_IS_READ_OK) {
                    if (cr->cmd_status & (1u << 16))
                        complete_mask |= 1u << slot;
                    if (cr->cmd_status & 1u)
                        ok_mask |= 1u << slot;
                }
                if (cmd_read_failed) {
                    core->read_failed = 1u;
                    break;
                }
            }
        }

        if (tcs_read_ok && !cmd_read_failed &&
            emitted_cmds == YUDI_ICC_CENSUS_CORE_SLOTS) {
            tr.complete_mask = complete_mask;
            tr.cmd_status_ok_mask = ok_mask;
            tr.masks_valid = 1u;
        } else {
            tr.complete_mask = 0u;
            tr.cmd_status_ok_mask = 0u;
            tr.masks_valid = 0u;
        }
        if (sink->tcs(sink_ctx, &tr) != 0)
            return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
        ++core->tcs_records;
        for (uint32_t slot = 0; slot < emitted_cmds; ++slot) {
            if (sink->cmd(sink_ctx, &commands[slot]) != 0)
                return YUDI_ICC_CENSUS_CORE_ERR_INPUT;
            ++core->cmd_records;
        }
        if (core->read_failed) break;
    }

    if (core->read_errors)
        return emit_summary(core, sink, sink_ctx, &summary,
                            YUDI_ICC_CENSUS_CORE_ERR_READ);
    return emit_summary(core, sink, sink_ctx, &summary,
                        YUDI_ICC_CENSUS_CORE_OK);
}
