/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Stage40 read-only apps DRV2 census core on the platform MMIO contract.
 *
 * One run reads HW_CONFIG, then for every caller-selected TCS reads CONTROL,
 * STATUS, CMD_ENABLE and WAIT_COMPLETE and all 16 command slots' MSGID, ADDR,
 * DATA and STATUS through read-only platform ops. It also validates and
 * summarizes caller-supplied command-db bytes. It never writes any register,
 * never enables AMC, never triggers, never cleans up, never reads or writes
 * CM3/HFI_INIT/DDR/SMMU, never starts the GPU and never touches display.
 *
 * Structured evidence preserves existing stage40 semantics:
 *   - read_errors counts every non-OK read status field (NOT_READ included),
 *     matching the stage40 yudi-icc-census-v1 records and summary;
 *   - timeout/partial/io counters distinguish failure causes without ever
 *     turning a failed or partial read into hardware zero;
 *   - bound is 1 only for a nonzero 16-byte boot session;
 *   - unknown_writers stays UNKNOWN (0), never NO_UNKNOWN_WRITERS;
 *   - floor_evidence stays NOT_ATTEMPTED (1), floor_bound/floor_source_ready
 *     stay 0; ownership, RSC generation, unified lock, cross-voter order,
 *     all-writers-current and unknown-writers-absent stay UNKNOWN/0;
 *   - commit_eligible, send_allowed, real_ddr_commit and
 *     absolute_commit_allowed are hard-zero. Register readback, stable reads
 *     and CMD_STATUS bits are not hardware RSC generation or global ownership;
 *   - write_operations stays 0; any write request through this module returns
 *     BLOCKED and never invokes platform write32.
 */
#ifndef YUDI_ICC_CENSUS_CORE_H
#define YUDI_ICC_CENSUS_CORE_H

#include <stdint.h>

#include "yudi_icc.h"
#include "yudi_icc_census.h"
#include "yudi_icc_sampler.h"
#include "yudi_rpmh_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_ICC_CENSUS_CORE_MAX_TCS YUDI_RPMH_PLATFORM_MAX_TCS
#define YUDI_ICC_CENSUS_CORE_SLOTS 16u
/* Existing stage40 stock apps profile: eight TCS numbered 0..7 in order. */
#define YUDI_ICC_CENSUS_CORE_PROFILE_TCS 8u

enum {
    YUDI_ICC_CENSUS_CORE_OK = 0,
    /* Mirrors stage40 -80/-81/-82; BLOCKED is the read-only write refusal. */
    YUDI_ICC_CENSUS_CORE_ERR_INPUT = -80,
    YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY = -81,
    YUDI_ICC_CENSUS_CORE_ERR_READ = -82,
    YUDI_ICC_CENSUS_CORE_ERR_BLOCKED = -83,
};

typedef struct {
    uint32_t seq;
    uint32_t tcs;
    uint32_t control, status, enabled, wait_mask;
    uint8_t control_status, status_status, enabled_status, wait_status;
    uint8_t masks_valid;
    uint32_t complete_mask, cmd_status_ok_mask;
} YudiIccCensusCoreTcs;

typedef struct {
    uint32_t seq;
    uint32_t tcs, slot;
    uint32_t msgid, addr, data, cmd_status;
    uint8_t msgid_status, addr_status, data_status, cmd_status_read;
} YudiIccCensusCoreCmd;

/* Explicit geometry record emitted after HW_CONFIG has been read/parsed. seq
 * is allocated from the same sequence high-water mark as TCS/CMD/summary. */
typedef struct {
    uint32_t seq;
    uint32_t controller_base, drv_window_base, window_size, drv_base;
    uint32_t drv_id, tcs_offset, wait_mask;
    uint32_t hw_config;
    uint8_t hw_read_status;
    int hw_read_rc;
    uint32_t cfg_attempted;
    int cfg_rc;
    uint32_t max_tcs, total_tcs;
    uint8_t rsc_domain, voter_index;
} YudiIccCensusCoreGeometry;

typedef struct {
    uint32_t seq;
    int rc;
    uint8_t boot_session[16];
    uint8_t bound;
    uint32_t tcs_records, cmd_records, read_errors;
    uint32_t timeout_reads, partial_reads, io_reads;
    uint32_t write_requests_blocked;
    uint8_t seq_overflow;
    YudiIccCensusCoreGeometry geometry;
    uint8_t cmd_db_valid;
    int cmd_db_rc;
    uint32_t cmd_db_slaves, cmd_db_entries, cmd_db_bcm_entries;
    /* Fixed stage40 evidence fields (same meanings as yudi-icc-census-v1). */
    uint8_t floor_bound, unknown_writers, ownership, rsc_generation_valid;
    uint32_t rsc_generation;
    uint8_t unified_lock, cross_voter_order, all_writers_current;
    uint8_t unknown_writers_absent, floor_evidence, floor_source_ready;
    uint8_t commit_eligible, send_allowed, real_ddr_commit;
    uint8_t absolute_commit_allowed, read_only, display_visited;
    uint32_t write_operations;
} YudiIccCensusCoreSummary;

/* All four callbacks are mandatory. Emission order is fixed wire order:
 *   geometry (only after HW_CONFIG pre-read), then whole TCS+CMD groups,
 *   then summary last. Pre-geometry failures emit no geometry record and only
 *   summary. A callback failure aborts immediately (ERR_INPUT) without a
 *   summary; callers must treat the log as truncated/invalid. */
typedef struct {
    int (*geometry)(void *ctx, const YudiIccCensusCoreGeometry *record);
    int (*tcs)(void *ctx, const YudiIccCensusCoreTcs *record);
    int (*cmd)(void *ctx, const YudiIccCensusCoreCmd *record);
    int (*summary)(void *ctx, const YudiIccCensusCoreSummary *summary);
} YudiIccCensusCoreSink;

typedef struct {
    uint32_t next_sequence;
    uint32_t write_requests_blocked;
    uint32_t tcs_records, cmd_records, read_errors;
    uint32_t timeout_reads, partial_reads, io_reads;
    uint8_t seq_overflow, read_failed;
} YudiIccCensusCore;

void yudi_icc_census_core_init(YudiIccCensusCore *core);
uint32_t yudi_icc_census_core_next_sequence(YudiIccCensusCore *core);

/* Read-only census run. The caller emits the seven fixed stage40 prefix
 * records (run, 4 writers, lock, floor) and sets next_sequence to the last
 * sequence already emitted (normally 7). The core then owns every subsequent
 * record and sequence:
 *   - pre-geometry failure (unbound session, bad ops/desc/domain, descriptor
 *     profile not 8 sequential TCS 0..7, bad command-db): no geometry, no
 *     TCS/CMD, summary only;
 *   - bound valid descriptor: reads HW_CONFIG, emits geometry next (normally
 *     seq 8), then if HW_CONFIG/parse/parsed-profile fails emits summary last
 *     (normally seq 9) with no TCS/CMD;
 *   - success/collection: geometry, then TCS i and its 16 CMD slots for i=0..7,
 *     then summary last (normally seq 145).
 * boot_session is the caller-parsed 16-byte boot UUID; all-zero is unbound and
 * fails with ERR_INPUT before any register read. Returns OK, ERR_INPUT,
 * ERR_GEOMETRY or ERR_READ. */
int yudi_icc_census_core_run(YudiIccCensusCore *core,
                             const YudiRpmhPlatformOps *ops,
                             const YudiRpmhPlatformDesc *desc,
                             const uint8_t boot_session[16],
                             const YudiIccCensusCoreSink *sink,
                             void *sink_ctx);

/* Any write request on the census path returns ERR_BLOCKED, increments
 * write_requests_blocked and never invokes platform write32. */
int yudi_icc_census_core_write_blocked(YudiIccCensusCore *core,
                                       const YudiRpmhPlatformOps *ops,
                                       const YudiRpmhPlatformDesc *desc,
                                       uint32_t offset, uint32_t value);

#ifdef __cplusplus
}
#endif
#endif
