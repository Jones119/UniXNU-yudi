/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 read-only census adapter: board read32-only ops -> S0 frozen core.
 *
 * This file owns only platform translation (geometry -> YudiRpmhPlatformDesc,
 * read32 closure, command-db read-only byte mirror) and the JSONL sink wiring.
 * It does not parse TCS/CMD/cmd-db or classify records; all traversal, ordering
 * and evidence semantics stay in S0 yudi_icc_census_core.c. No write32 callback
 * is supplied or called. */
#include "yudi_stage40_census_adapter.h"

#include "yudi_cx_power.h"
#include "yudi_icc_census.h"
#include "yudi_icc_census_core.h"
#include "yudi_icc_census_jsonl.h"
#include "yudi_rpmh_platform.h"
#include "yudi_session_id.h"

/* Register-layout constant already used by the stage40 path (not a physical
 * board address; physical geometry comes only from platform data). */
#define YUDI_STAGE40_HW_CONFIG_OFFSET 0x0cu

extern char bootsessionuuid_string[37];

#ifdef YUDI_STAGE40_CENSUS_ADAPTER_HOST_TEST
extern int yudi_stage40_census_adapter_host_sink_fault(const char *kind,
                                                       uint32_t seq);
extern void yudi_stage40_census_adapter_host_tcs_ids(uint32_t ids[16]);
#endif

typedef struct {
    const YudiStage40ReadOps *read_ops;
} PlatformReadCtx;

typedef struct {
    char session[37];
} AdapterSinkCtx;

static uint8_t g_cmd_db_bytes[YUDI_STAGE40_MAX_CMD_DB_SIZE];

static void adapter_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int sink_should_fail(const char *kind, uint32_t seq)
{
#ifdef YUDI_STAGE40_CENSUS_ADAPTER_HOST_TEST
    return yudi_stage40_census_adapter_host_sink_fault(kind, seq) != 0;
#else
    (void)kind;
    (void)seq;
    return 0;
#endif
}

static int platform_read32(void *ctx, uint32_t offset, uint32_t *value)
{
    PlatformReadCtx *read_ctx = (PlatformReadCtx *)ctx;
    uint32_t observed = 0;
    int rc;

    if (!read_ctx || !read_ctx->read_ops || !read_ctx->read_ops->read32 ||
        !value)
        return YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL;
    rc = read_ctx->read_ops->read32(read_ctx->read_ops->ctx,
                                    YUDI_STAGE40_RSC_WINDOW, offset,
                                    &observed);
    if (rc == YUDI_STAGE40_OK) {
        *value = observed;
        return YUDI_RPMH_PLATFORM_READ_OK;
    }
    if (rc == YUDI_STAGE40_ERR_MMIO)
        return YUDI_RPMH_PLATFORM_READ_ERR_IO;
    return YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL;
}

static void emit_prefix(const char *session, int session_rc)
{
    yudi_icc_census_jsonl_run(session, 1u, session_rc);
    yudi_icc_census_jsonl_writer(
        session, 2u, YUDI_ICC_CENSUS_WRITER_KEYBOARD, 0u,
        YUDI_ICC_CENSUS_WRITER_DIRECT_RPMH, "keyboard-ldo12-ldo13");
    yudi_icc_census_jsonl_writer(
        session, 3u, YUDI_ICC_CENSUS_WRITER_DISPLAY_VOTER1, 1u,
        YUDI_ICC_CENSUS_WRITER_DISPLAY, "display-voter1");
    yudi_icc_census_jsonl_writer(
        session, 4u, YUDI_ICC_CENSUS_WRITER_GPU_DIAGNOSTIC, 0u,
        YUDI_ICC_CENSUS_WRITER_READ_ONLY_DIAG, "gpu-rsc-diagnostic");
    yudi_icc_census_jsonl_writer(
        session, 5u, YUDI_ICC_CENSUS_WRITER_FUTURE_DDR, 0u,
        YUDI_ICC_CENSUS_WRITER_FUTURE_ICC, "future-icc-ddr-commit");
    yudi_icc_census_jsonl_lock(session, 6u);
    yudi_icc_census_jsonl_floor(session, 7u);
}

static void build_desc(const YudiStage40Geometry *geometry,
                       YudiRpmhPlatformDesc *desc)
{
    adapter_zero(desc, sizeof(*desc));
    desc->struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
    desc->struct_size = (uint32_t)sizeof(*desc);
    desc->controller_base = geometry->controller_base;
    desc->drv_window_base = geometry->drv_window_base;
    desc->window_size = geometry->drv_window_size;
    desc->drv_base = 0u;
    desc->tcs_offset = geometry->tcs_offset;
    desc->tcs_stride = YUDI_RSC_TCS_STRIDE;
    /* Existing stage40 stock-apps profile: core requires eight sequential TCS
     * 0..7; HW_CONFIG/parsed-profile mismatch is reported by the core after
     * geometry emission (e.g. total_tcs 7/6), not hidden here. */
    desc->tcs_count = YUDI_ICC_CENSUS_CORE_PROFILE_TCS;
    for (uint32_t i = 0; i < YUDI_RPMH_PLATFORM_MAX_TCS; ++i)
        desc->tcs_ids[i] = i;
#ifdef YUDI_STAGE40_CENSUS_ADAPTER_HOST_TEST
    {
        uint32_t ids[YUDI_RPMH_PLATFORM_MAX_TCS];
        for (uint32_t i = 0; i < YUDI_RPMH_PLATFORM_MAX_TCS; ++i) ids[i] = i;
        yudi_stage40_census_adapter_host_tcs_ids(ids);
        for (uint32_t i = 0; i < YUDI_RPMH_PLATFORM_MAX_TCS; ++i)
            desc->tcs_ids[i] = ids[i];
    }
#endif
    desc->hw_config_offset = YUDI_STAGE40_HW_CONFIG_OFFSET;
    desc->wait_mask = geometry->wait_mask;
    for (uint32_t i = 0; i < YUDI_RPMH_PLATFORM_MAX_CELLS; ++i)
        desc->cells[i] = geometry->tcs_config[i];
    desc->cells_count = YUDI_STAGE40_TCS_CONFIG_CELLS;
    desc->rsc_domain = geometry->voter_index;
    desc->voter_index = geometry->voter_index;
    desc->drv_id = geometry->drv_id <= 0xffu
                       ? (uint8_t)geometry->drv_id
                       : 0xffu;
    desc->cmd_db_bytes = NULL;
    desc->cmd_db_len = 0u;
}

static int can_prefetch_cmd_db(const YudiStage40Geometry *geometry,
                               const YudiRpmhPlatformDesc *desc,
                               const YudiRpmhPlatformOps *ops)
{
    if (yudi_stage40_geometry_validate(geometry) != YUDI_STAGE40_OK)
        return 0;
    if (geometry->drv_id > 0xffu)
        return 0;
    if (yudi_rpmh_platform_validate_ops(ops) != YUDI_RPMH_PLATFORM_OK)
        return 0;
    if (yudi_rpmh_platform_validate_desc(desc) != YUDI_RPMH_PLATFORM_OK)
        return 0;
    if (desc->rsc_domain != YUDI_ICC_CENSUS_RSC_APPS ||
        desc->voter_index != 0u)
        return 0;
    if (desc->tcs_count != YUDI_ICC_CENSUS_CORE_PROFILE_TCS)
        return 0;
    for (uint32_t i = 0; i < desc->tcs_count; ++i)
        if (desc->tcs_ids[i] != i) return 0;
    if (geometry->cmd_db_size == 0u ||
        geometry->cmd_db_size > sizeof(g_cmd_db_bytes) ||
        (geometry->cmd_db_size & 3u) != 0u)
        return 0;
    return 1;
}

static int read_cmd_db_bytes(const YudiStage40Geometry *geometry,
                             const YudiStage40ReadOps *read_ops)
{
    uint32_t size = geometry->cmd_db_size;
    for (uint32_t offset = 0; offset < size; offset += 4u) {
        uint32_t word = 0;
        if (read_ops->read32(read_ops->ctx, YUDI_STAGE40_CMD_DB_WINDOW,
                             offset, &word) != YUDI_STAGE40_OK)
            return 0;
        g_cmd_db_bytes[offset + 0u] = (uint8_t)(word & 0xffu);
        g_cmd_db_bytes[offset + 1u] = (uint8_t)((word >> 8) & 0xffu);
        g_cmd_db_bytes[offset + 2u] = (uint8_t)((word >> 16) & 0xffu);
        g_cmd_db_bytes[offset + 3u] = (uint8_t)((word >> 24) & 0xffu);
    }
    return 1;
}

static int sink_geometry(void *ctx,
                         const YudiIccCensusCoreGeometry *record)
{
    AdapterSinkCtx *sink_ctx = (AdapterSinkCtx *)ctx;
    if (!sink_ctx || !record) return -1;
    if (sink_should_fail("geometry", record->seq)) return -1;
    yudi_icc_census_jsonl_geometry(
        sink_ctx->session, record->seq, record->controller_base,
        record->drv_window_base, record->drv_id, record->tcs_offset,
        record->wait_mask, record->hw_config, record->hw_read_status,
        (int)record->cfg_attempted, record->cfg_rc, record->max_tcs,
        record->total_tcs);
    return 0;
}

static int sink_tcs(void *ctx, const YudiIccCensusCoreTcs *record)
{
    AdapterSinkCtx *sink_ctx = (AdapterSinkCtx *)ctx;
    if (!sink_ctx || !record) return -1;
    if (sink_should_fail("tcs", record->seq)) return -1;
    yudi_icc_census_jsonl_tcs(
        sink_ctx->session, record->seq, record->tcs, record->control,
        record->control_status, record->status, record->status_status,
        record->enabled, record->enabled_status, record->wait_mask,
        record->wait_status, record->complete_mask,
        record->cmd_status_ok_mask, record->masks_valid);
    return 0;
}

static int sink_cmd(void *ctx, const YudiIccCensusCoreCmd *record)
{
    AdapterSinkCtx *sink_ctx = (AdapterSinkCtx *)ctx;
    if (!sink_ctx || !record) return -1;
    if (sink_should_fail("cmd", record->seq)) return -1;
    yudi_icc_census_jsonl_cmd(
        sink_ctx->session, record->seq, record->tcs, record->slot,
        record->msgid, record->msgid_status, record->addr, record->addr_status,
        record->data, record->data_status, record->cmd_status,
        record->cmd_status_read);
    return 0;
}

static int sink_summary(void *ctx,
                        const YudiIccCensusCoreSummary *summary)
{
    AdapterSinkCtx *sink_ctx = (AdapterSinkCtx *)ctx;
    if (!sink_ctx || !summary) return -1;
    if (sink_should_fail("summary", summary->seq)) return -1;
    yudi_icc_census_jsonl_summary(
        sink_ctx->session, summary->seq, summary->rc, summary->tcs_records,
        summary->cmd_records, summary->read_errors, summary->bound);
    return 0;
}

int yudi_stage40_census_adapter_run(const YudiStage40Geometry *geometry,
                                    const YudiStage40ReadOps *read_ops)
{
    YudiIccCensusCore core;
    YudiIccCensusCoreSink sink;
    YudiRpmhPlatformDesc desc;
    YudiRpmhPlatformOps ops;
    PlatformReadCtx read_ctx;
    AdapterSinkCtx sink_ctx;
    uint8_t session[YUDI_SESSION_ID_BYTES];
    int session_rc;

    if (!geometry || !read_ops || !read_ops->read32)
        return YUDI_ICC_CENSUS_CORE_ERR_INPUT;

    adapter_zero(session, sizeof(session));
    adapter_zero(&sink_ctx, sizeof(sink_ctx));
    adapter_zero(&read_ctx, sizeof(read_ctx));
    adapter_zero(&ops, sizeof(ops));
    adapter_zero(&desc, sizeof(desc));
    adapter_zero(&sink, sizeof(sink));

    session_rc = yudi_session_id_parse(bootsessionuuid_string, session);
    if (session_rc != 0) adapter_zero(session, sizeof(session));
    yudi_icc_census_jsonl_format_session(sink_ctx.session, session);

    yudi_icc_census_core_init(&core);
    emit_prefix(sink_ctx.session, session_rc);
    core.next_sequence = 7u;

    read_ctx.read_ops = read_ops;
    ops.struct_version = YUDI_RPMH_PLATFORM_ABI_VERSION;
    ops.struct_size = (uint32_t)sizeof(ops);
    ops.ctx = &read_ctx;
    ops.read32 = platform_read32;
    ops.write32 = NULL;

    build_desc(geometry, &desc);
    if (session_rc == 0 && can_prefetch_cmd_db(geometry, &desc, &ops) &&
        read_cmd_db_bytes(geometry, read_ops)) {
        desc.cmd_db_bytes = g_cmd_db_bytes;
        desc.cmd_db_len = (size_t)geometry->cmd_db_size;
    }

    sink.geometry = sink_geometry;
    sink.tcs = sink_tcs;
    sink.cmd = sink_cmd;
    sink.summary = sink_summary;
    return yudi_icc_census_core_run(&core, &ops, &desc, session, &sink,
                                    &sink_ctx);
}
