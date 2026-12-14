/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 one-shot read-only apps DRV2 collector. No write callback exists. */
#ifndef YUDI_ICC_CENSUS_PROBE_H
#define YUDI_ICC_CENSUS_PROBE_H

#include <stdint.h>
#include "yudi_icc_sampler.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_ICP_OK = 0,
    YUDI_ICP_ERR_INPUT = -80,
    YUDI_ICP_ERR_GEOMETRY = -81,
    YUDI_ICP_ERR_READ = -82,
};

#define YUDI_ICP_SLOTS 16u

typedef struct {
    int (*read_reg)(void *ctx, uint32_t offset, uint32_t *value);
    uint32_t (*next_seq)(void *ctx);
    void *ctx;
} YudiIccCensusProbeIo;

typedef struct {
    uint32_t seq;
    uint32_t tcs, slot;
    uint32_t control, status, enabled, wait_mask;
    uint8_t control_status, status_status, enabled_status, wait_status;
    uint32_t complete_mask, cmd_status_ok_mask;
    uint8_t masks_valid;
} YudiIccCensusProbeTcs;

typedef struct {
    uint32_t seq;
    uint32_t tcs, slot;
    uint32_t msgid, addr, data, cmd_status;
    uint8_t msgid_status, addr_status, data_status, cmd_status_read;
} YudiIccCensusProbeCmd;

typedef struct {
    uint32_t seq, rc, tcs_records, cmd_records, read_errors;
} YudiIccCensusProbeSummary;

typedef struct {
    int (*tcs)(void *ctx, const YudiIccCensusProbeTcs *);
    int (*cmd)(void *ctx, const YudiIccCensusProbeCmd *);
    int (*summary)(void *ctx, const YudiIccCensusProbeSummary *);
} YudiIccCensusProbeSink;

typedef struct {
    YudiIccSamplerVoterConfig config;
    YudiIccRscConfig parsed;
    uint32_t next_sequence;
    uint32_t read_errors;
    uint32_t tcs_records, cmd_records;
    YudiIccCensusProbeCmd commands[YUDI_ICP_SLOTS];
} YudiIccCensusProbe;

void yudi_icc_census_probe_init(YudiIccCensusProbe *probe);
uint32_t yudi_icc_census_probe_next_sequence(YudiIccCensusProbe *probe);

/* hw_config has already been read by the adapter. Parsing and all subsequent
 * accesses are reads through io. The initial sequence is supplied by caller
 * after run/writer/phase/lock/geometry records. */
int yudi_icc_census_probe_run(YudiIccCensusProbe *probe,
                               const YudiIccCensusProbeIo *io,
                               const YudiIccCensusProbeSink *sink,
                               void *sink_ctx, uint32_t hw_config);

#ifdef __cplusplus
}
#endif
#endif
