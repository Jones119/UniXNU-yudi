/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Shared stage40 yudi-icc-census-v1 JSONL emitter.
 *
 * Both the legacy yudi_icc_census_xnu.cpp adapter and the S0-core-backed
 * stage40 board adapter emit through this module so the wire field order,
 * null-on-failed-read rule and fixed safety fields stay in one place.
 * This module only formats already-classified records; it contains no census
 * parsing, classification or MMIO logic. */
#ifndef YUDI_ICC_CENSUS_JSONL_H
#define YUDI_ICC_CENSUS_JSONL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void yudi_icc_census_jsonl_format_session(char out[37],
                                          const uint8_t bytes[16]);
void yudi_icc_census_jsonl_run(const char *session, uint32_t seq,
                               int session_parse_rc);
void yudi_icc_census_jsonl_writer(const char *session, uint32_t seq,
                                  uint32_t writer, uint32_t voter,
                                  uint32_t kind, const char *name);
void yudi_icc_census_jsonl_lock(const char *session, uint32_t seq);
void yudi_icc_census_jsonl_floor(const char *session, uint32_t seq);
void yudi_icc_census_jsonl_geometry(
    const char *session, uint32_t seq, uint32_t controller_base,
    uint32_t drv_window_base, uint32_t drv_id, uint32_t tcs_offset,
    uint32_t wait_mask, uint32_t hw_config, uint8_t hw_read_status,
    int cfg_attempted, int cfg_rc, uint32_t max_tcs, uint32_t total_tcs);
void yudi_icc_census_jsonl_tcs(
    const char *session, uint32_t seq, uint32_t tcs, uint32_t control,
    uint8_t control_status, uint32_t status, uint8_t status_status,
    uint32_t enabled, uint8_t enabled_status, uint32_t wait_mask,
    uint8_t wait_status, uint32_t complete_mask,
    uint32_t cmd_status_ok_mask, uint8_t masks_valid);
void yudi_icc_census_jsonl_cmd(
    const char *session, uint32_t seq, uint32_t tcs, uint32_t slot,
    uint32_t msgid, uint8_t msgid_status, uint32_t addr, uint8_t addr_status,
    uint32_t data, uint8_t data_status, uint32_t cmd_status,
    uint8_t cmd_status_read);
void yudi_icc_census_jsonl_summary(const char *session, uint32_t seq, int rc,
                                   uint32_t tcs_records, uint32_t cmd_records,
                                   uint32_t read_errors, uint8_t bound);

#ifdef __cplusplus
}
#endif
#endif
