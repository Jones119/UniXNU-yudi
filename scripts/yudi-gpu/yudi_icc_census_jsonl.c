/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_icc_census_jsonl.h"

#include "yudi_icc_census.h"
#include "yudi_icc_sampler.h"

/* Kernel/host provides C-linkage IOLog; host tests also provide it. */
#ifdef __cplusplus
extern "C" {
#endif
extern void IOLog(const char *format, ...);
#ifdef __cplusplus
}
#endif

static void common(const char *kind, const char *session, uint32_t seq)
{
    IOLog("yudi-icc-census "
          "{\"kind\":\"%s\",\"schema\":1,\"domain\":\"%s\",\"session\":\"%s\",\"seq\":%u",
          kind, YUDI_ICC_CENSUS_DOMAIN, session, seq);
}

static void value_or_null(uint32_t value, uint8_t status)
{
    if (status == YUDI_IS_READ_OK) IOLog("%u", value);
    else IOLog("null");
}

void yudi_icc_census_jsonl_format_session(char out[37],
                                          const uint8_t bytes[16])
{
    static const char hex[] = "0123456789abcdef";
    unsigned pos = 0;

    if (!out || !bytes) return;
    for (unsigned i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[pos++] = '-';
        out[pos++] = hex[(bytes[i] >> 4) & 0xfu];
        out[pos++] = hex[bytes[i] & 0xfu];
    }
    out[pos] = '\0';
}

void yudi_icc_census_jsonl_run(const char *session, uint32_t seq,
                               int session_parse_rc)
{
    common("run", session, seq);
    IOLog(",\"stage\":40,\"voter\":0,\"domain_id\":0,"
          "\"geometry_source\":\"stock_fdt\",\"xnu_runtime_enumerated\":0,"
          "\"session_parse_rc\":%d,\"display_visited\":0,"
          "\"read_only\":1,\"write_operations\":0}" "\n",
          session_parse_rc);
}

void yudi_icc_census_jsonl_writer(const char *session, uint32_t seq,
                                  uint32_t writer, uint32_t voter,
                                  uint32_t kind, const char *name)
{
    common("writer", session, seq);
    IOLog(",\"writer\":%u,\"rsc_domain\":0,\"voter\":%u,\"writer_kind\":%u,"
          "\"name\":\"%s\",\"static_known\":1,\"runtime_observed\":0,"
          "\"selection\":1,\"msgid_write\":1,\"addr_write\":1,\"data_write\":1,"
          "\"command_enable\":1,\"wait_write\":1,\"trigger\":1,"
          "\"completion\":1,\"cleanup\":1,\"generation_current\":0,"
          "\"freshness\":0,\"retained\":0,\"safe_reject\":0}" "\n",
          writer, voter, kind, name);
}

void yudi_icc_census_jsonl_lock(const char *session, uint32_t seq)
{
    common("lock", session, seq);
    IOLog(",\"writer\":0,\"rsc_domain\":0,\"voter\":0,"
          "\"ownership\":0,\"rsc_generation_valid\":0,\"rsc_generation\":0,"
          "\"unified_lock\":0,\"cross_voter_order\":0,"
          "\"all_writers_current\":0,\"unknown_writers_absent\":0,"
          "\"unknown_writer_present\":0,\"floor_ready\":0}" "\n");
}

void yudi_icc_census_jsonl_floor(const char *session, uint32_t seq)
{
    common("floor", session, seq);
    IOLog(",\"floor_evidence\":1,\"floor_source_ready\":0,"
          "\"floor_bound\":0,\"node_count\":0,\"runtime_nodes\":0,"
          "\"stock_zero_nodes\":0,\"unresolved_nodes\":0}" "\n");
}

void yudi_icc_census_jsonl_geometry(
    const char *session, uint32_t seq, uint32_t controller_base,
    uint32_t drv_window_base, uint32_t drv_id, uint32_t tcs_offset,
    uint32_t wait_mask, uint32_t hw_config, uint8_t hw_read_status,
    int cfg_attempted, int cfg_rc, uint32_t max_tcs, uint32_t total_tcs)
{
    common("geometry", session, seq);
    IOLog(",\"controller_base\":%u,\"drv_window_base\":%u,\"drv_id\":%u,"
          "\"tcs_offset\":%u,\"wait_mask\":%u,\"hw_config\":",
          controller_base, drv_window_base, drv_id, tcs_offset, wait_mask);
    value_or_null(hw_config, hw_read_status);
    IOLog(",\"hw_read_status\":%u,\"cfg_attempted\":%d,\"cfg_rc\":%d,"
          "\"max_tcs\":%u,\"total_tcs\":%u}" "\n",
          hw_read_status, cfg_attempted, cfg_rc, max_tcs, total_tcs);
}

void yudi_icc_census_jsonl_tcs(
    const char *session, uint32_t seq, uint32_t tcs, uint32_t control,
    uint8_t control_status, uint32_t status, uint8_t status_status,
    uint32_t enabled, uint8_t enabled_status, uint32_t wait_mask,
    uint8_t wait_status, uint32_t complete_mask,
    uint32_t cmd_status_ok_mask, uint8_t masks_valid)
{
    common("tcs", session, seq);
    IOLog(",\"rsc_domain\":0,\"voter\":0,\"tcs\":%u,\"slot\":0,"
          "\"ledger_generation\":0,\"observed_generation\":0,"
          "\"rsc_generation\":0,\"rsc_generation_valid\":0,\"freshness\":0,"
          "\"control\":", tcs);
    value_or_null(control, control_status);
    IOLog(",\"control_status\":%u,\"status\":", control_status);
    value_or_null(status, status_status);
    IOLog(",\"status_status\":%u,\"enabled\":", status_status);
    value_or_null(enabled, enabled_status);
    IOLog(",\"enabled_status\":%u,\"wait_mask\":", enabled_status);
    value_or_null(wait_mask, wait_status);
    IOLog(",\"wait_status\":%u,\"complete_mask\":%u,"
          "\"cmd_status_ok_mask\":%u,\"masks_valid\":%u}" "\n",
          wait_status, complete_mask, cmd_status_ok_mask, masks_valid);
}

void yudi_icc_census_jsonl_cmd(
    const char *session, uint32_t seq, uint32_t tcs, uint32_t slot,
    uint32_t msgid, uint8_t msgid_status, uint32_t addr, uint8_t addr_status,
    uint32_t data, uint8_t data_status, uint32_t cmd_status,
    uint8_t cmd_status_read)
{
    common("cmd", session, seq);
    IOLog(",\"rsc_domain\":0,\"voter\":0,\"tcs\":%u,\"slot\":%u,"
          "\"ledger_generation\":0,\"observed_generation\":0,"
          "\"rsc_generation\":0,\"rsc_generation_valid\":0,\"freshness\":0,"
          "\"msgid\":", tcs, slot);
    value_or_null(msgid, msgid_status);
    IOLog(",\"msgid_status\":%u,\"addr\":", msgid_status);
    value_or_null(addr, addr_status);
    IOLog(",\"addr_status\":%u,\"data\":", addr_status);
    value_or_null(data, data_status);
    IOLog(",\"data_status\":%u,\"cmd_status\":", data_status);
    value_or_null(cmd_status, cmd_status_read);
    IOLog(",\"cmd_status_read\":%u}" "\n", cmd_status_read);
}

void yudi_icc_census_jsonl_summary(const char *session, uint32_t seq, int rc,
                                   uint32_t tcs_records, uint32_t cmd_records,
                                   uint32_t read_errors, uint8_t bound)
{
    common("summary", session, seq);
    IOLog(",\"rc\":%d,\"tcs_records\":%u,\"cmd_records\":%u,\"read_errors\":%u,"
          "\"bound\":%u,\"floor_bound\":0,\"unknown_writers\":0,"
          "\"ownership\":0,\"rsc_generation_valid\":0,\"unified_lock\":0,"
          "\"cross_voter_order\":0,\"all_writers_current\":0,"
          "\"unknown_writers_absent\":0,\"floor_evidence\":1,"
          "\"floor_source_ready\":0,\"commit_eligible\":0,"
          "\"send_allowed\":0,\"real_ddr_commit\":0,"
          "\"absolute_commit_allowed\":0}" "\n",
          rc, tcs_records, cmd_records, read_errors, bound);
}
