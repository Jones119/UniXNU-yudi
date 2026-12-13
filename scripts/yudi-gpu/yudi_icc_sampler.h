/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_ICC_SAMPLER_H
#define YUDI_ICC_SAMPLER_H
#include <stdint.h>
#include "yudi_icc.h"
#include "yudi_session_id.h"
#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IS_DOMAIN "yudi-icc-sampler-v1"
#define YUDI_IS_MAX_VOTERS 2u
#define YUDI_IS_MAX_TCS 16u
#define YUDI_IS_MAX_CMDS 16u
#define YUDI_IS_ROUNDS 2u
#define YUDI_IS_INTERVAL_US 100000u
#define YUDI_IS_TIME_OK 0
#define YUDI_IS_TIME_UNAVAILABLE 1
#define YUDI_IS_TIME_ERROR 2
#define YUDI_IS_WINDOW_SIZE 0x10000u

enum {
    YUDI_IS_READ_OK = 0,
    YUDI_IS_READ_NOT_READ = 1,
    YUDI_IS_READ_ERROR = 2
};
enum {
    YUDI_IS_FRESH_BASELINE = 0,
    YUDI_IS_FRESH_STABLE = 1,
    YUDI_IS_FRESH_CHANGED = 2,
    YUDI_IS_FRESH_INCOMPLETE = 3
};
enum {
    YUDI_IS_OK = 0,
    YUDI_IS_ERR_INPUT = -60,
    YUDI_IS_ERR_GEOMETRY = -61,
    YUDI_IS_ERR_SEQUENCE = -62,
    YUDI_IS_ERR_STATE = -63,
    YUDI_IS_ERR_READ = -64,
    YUDI_IS_ERR_SINK = -65
};

typedef struct {
    uint32_t controller_base, drv_window_base;
    uint32_t tcs_offset, hw_config, wait_mask;
    uint32_t cells[10];
    uint16_t drv_index, drv_id;
    uint8_t voter_index;
} YudiIccSamplerVoterConfig;

typedef struct {
    int (*read_reg)(void *ctx, unsigned voter, uint32_t offset,
                    uint32_t *value);
    int (*now_ns)(void *ctx, uint64_t *value);
    void *ctx;
} YudiIccSamplerIo;

typedef struct {
    uint64_t start_ns, end_ns;
    uint32_t seq, drv_seq, irq_enable, irq_status;
    uint8_t voter, round, time_status;
    uint8_t irq_enable_status, irq_status_status;
} YudiIccSamplerDrvRecord;

typedef struct {
    uint32_t seq, drv_seq, complete_mask, cmd_status_ok_mask;
    uint32_t control, status, enabled, wait_mask;
    uint64_t start_ns, end_ns;
    uint8_t voter, round, tcs, group, group_offset, freshness, time_status;
    uint8_t control_status, status_status, enabled_status, wait_status;
} YudiIccSamplerTcsRecord;

typedef struct {
    uint32_t seq, drv_seq;
    uint32_t msgid, addr, data, cmd_status;
    uint8_t voter, round, tcs, slot;
    uint8_t msgid_status, addr_status, data_status, cmd_status_read;
} YudiIccSamplerCmdRecord;

typedef struct {
    int (*drv)(void *ctx, const YudiIccSamplerDrvRecord *);
    int (*tcs)(void *ctx, const YudiIccSamplerTcsRecord *);
    int (*cmd)(void *ctx, const YudiIccSamplerCmdRecord *);
} YudiIccSamplerSink;

typedef struct {
    uint32_t control, status, enabled, wait_mask;
    uint32_t msgid[YUDI_IS_MAX_CMDS];
    uint32_t addr[YUDI_IS_MAX_CMDS];
    uint32_t data[YUDI_IS_MAX_CMDS];
    uint32_t cmd_status[YUDI_IS_MAX_CMDS];
} YudiIccSamplerValues;

typedef struct {
    YudiIccSamplerVoterConfig config[YUDI_IS_MAX_VOTERS];
    YudiIccRscConfig parsed[YUDI_IS_MAX_VOTERS];
    YudiIccSamplerValues values[YUDI_IS_MAX_VOTERS][YUDI_IS_ROUNDS][YUDI_IS_MAX_TCS];
    uint8_t valid[YUDI_IS_MAX_VOTERS][YUDI_IS_ROUNDS][YUDI_IS_MAX_TCS];
    uint8_t complete[YUDI_IS_MAX_VOTERS][YUDI_IS_ROUNDS][YUDI_IS_MAX_TCS];
    uint32_t voter_count, rounds, next_round, sequence;
    uint32_t drv_records, tcs_records, cmd_records, read_errors;
    YudiIccSamplerIo io;
    YudiIccSamplerSink sink;
    void *sink_ctx;
} YudiIccSampler;

int yudi_icc_sampler_voter_config(unsigned voter,
                                  YudiIccSamplerVoterConfig *out);
int yudi_icc_sampler_init(YudiIccSampler *s,
                          const uint8_t session[YUDI_SESSION_ID_BYTES],
                          const YudiIccSamplerVoterConfig *voters,
                          unsigned voter_count, unsigned rounds,
                          const YudiIccSamplerIo *io,
                          const YudiIccSamplerSink *sink, void *sink_ctx);
int yudi_icc_sampler_round(YudiIccSampler *s, unsigned round);

#ifdef __cplusplus
}
#endif
#endif
