/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Offline RPMh/ICC adapter on top of yudi_rpmh_transport.
 *
 * All geometry, TCS identifier/offsets and BCM resource names come from caller
 * platform data. There are no built-in slots, addresses, command tables or
 * power tables, and no diting-derived tables.
 *
 * Register access is isolated behind YudiRpmhAdapterOps. Production only
 * accepts YUDI_RPMH_BACKEND_PLATFORM with an explicit, platform-supplied
 * YudiRpmhRegOps bundle (for example yudi_rpmh_xnu.cpp mapping the ADT RSC DRV
 * window); NONE/REAL_MMIO/unknown backends still return
 * YUDI_RPMH_ADAPTER_ERR_BACKEND before any command work. No default backend,
 * boot-arg or call site installs one. Host test builds define
 * YUDI_RPMH_ADAPTER_HOST_TEST and accept TEST_OPS or PLATFORM with fake
 * callbacks; production compiles no fake/test backend branch.
 */
#ifndef YUDI_RPMH_ADAPTER_H
#define YUDI_RPMH_ADAPTER_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_rpmh_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RPMH_ADAPTER_MAGIC 0x59524144u /* "YRAD" */
#define YUDI_RPMH_ADAPTER_VERSION 1u
#define YUDI_RPMH_ADAPTER_MAX_BCMS YUDI_RPMH_MAX_COMMANDS
#define YUDI_RPMH_ADAPTER_MSGID_WRITE (8u | (1u << 16))

enum {
    YUDI_RPMH_ADAPTER_OK = 0,
    YUDI_RPMH_ADAPTER_ERR_INPUT = -220,
    YUDI_RPMH_ADAPTER_ERR_STATE = -221,
    /* Missing or unimplemented platform backend: UNSUPPORTED/BLOCKED. */
    YUDI_RPMH_ADAPTER_ERR_BACKEND = -222,
    YUDI_RPMH_ADAPTER_ERR_TCS = -223,
    YUDI_RPMH_ADAPTER_ERR_CMD_DB = -224,
    YUDI_RPMH_ADAPTER_ERR_VOTE = -225,
    YUDI_RPMH_ADAPTER_ERR_RETAINED = -226,
    YUDI_RPMH_ADAPTER_ERR_REENTRY = -227,
};

enum {
    YUDI_RPMH_BACKEND_NONE = 0,
    /* Reserved value 1 is the host-test fake backend and is declared only in
     * yudi_rpmh_adapter_test.h; production refuses value 1 like any unknown. */
    /* Reserved but always refused by production adapter logic. */
    YUDI_RPMH_BACKEND_REAL_MMIO = 2,
    /* Trusted XNU platform-supplied MMIO ops (see yudi_rpmh_xnu.cpp). Only
     * accepted with an explicit reg_ops pointer; production still refuses
     * NONE/REAL_MMIO/unknown and has no default backend. */
    YUDI_RPMH_BACKEND_PLATFORM = 3,
};

/* Caller-supplied TCS geometry relative to the caller's RPMh window base. */
typedef struct {
    uint32_t rsc_base;
    uint32_t tcs_offset;
    uint32_t tcs_stride;
    uint32_t tcs_id; /* caller-selected 0..31; no default slot */
    uint32_t drv_wait_clear;
    uint32_t drv_irq_status;
    uint32_t drv_irq_clear;
    uint32_t clear_timeout_us;
    uint32_t poll_interval_us;
} YudiRpmhTcsPlatform;

/* Caller platform data: command-db snapshot and TCS geometry. */
typedef struct {
    const uint8_t *cmd_db_bytes;
    size_t cmd_db_bytes_len;
    YudiRpmhTcsPlatform tcs;
} YudiRpmhPlatformData;

/* One caller-described BCM vote. Resource name/address/unit/width are resolved
 * through command-db; symmetry/bandwidth inputs come from the caller. */
typedef struct {
    const char *name;
    uint32_t slot;         /* caller-selected command slot 0..15 */
    uint32_t address_delta; /* added to the command-db resource address */
    uint32_t channels;
    uint32_t buswidth;
    uint32_t enable_mask;
    uint32_t avg_kbps;
    uint32_t peak_kbps;
    uint32_t wait_complete; /* 0 or 1 */
} YudiRpmhBcmVoteSpec;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t backend;
    const YudiRpmhRegOps *reg_ops; /* required only for TEST_OPS */
} YudiRpmhAdapterOps;

typedef enum {
    YUDI_RPMH_OUTCOME_NONE = 0,
    YUDI_RPMH_OUTCOME_COMPLETE = 1,
    YUDI_RPMH_OUTCOME_TIMEOUT = 2,
    YUDI_RPMH_OUTCOME_PARTIAL = 3,
    YUDI_RPMH_OUTCOME_UNCONFIRMED = 4,
    YUDI_RPMH_OUTCOME_BUSY = 5,
    YUDI_RPMH_OUTCOME_IO = 6,
    YUDI_RPMH_OUTCOME_CLEANUP_FAILED = 7,
    YUDI_RPMH_OUTCOME_RETAINED = 8,
    YUDI_RPMH_OUTCOME_BLOCKED = 9,
    YUDI_RPMH_OUTCOME_INVALID = 10,
    YUDI_RPMH_OUTCOME_REENTRY = 11,
} YudiRpmhAdapterOutcome;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t backend;
    uint32_t tcs_id;
    uint32_t command_count;
    uint32_t bcm_count;
    YudiRpmhTcsDesc tcs_desc;
    YudiRpmhResult transport;
    int adapter_rc;
    int transport_rc;
    YudiRpmhAdapterOutcome outcome;
    unsigned complete;
    unsigned timed_out;
    unsigned partial;
    unsigned retained;
    unsigned stale_or_unconfirmed;
    unsigned cleanup_failed;
    unsigned started;
} YudiRpmhAdapterResult;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t retained;
    uint32_t reserved;
    YudiRpmhTransport transport;
} YudiRpmhAdapter;

/* No real MMIO backend is implemented in this module. Always 0. */
unsigned yudi_rpmh_adapter_real_mmio_available(void);

/* Zero-init the storage before the first init. Re-init of a retained adapter
 * or live BUSY transport is refused. */
int yudi_rpmh_adapter_init(YudiRpmhAdapter *adapter);

/* Derive and validate a transport descriptor from caller platform geometry.
 * Rejects unaligned/overflowing geometry and missing timeouts. */
int yudi_rpmh_adapter_derive_tcs(const YudiRpmhTcsPlatform *platform,
                                 YudiRpmhTcsDesc *out);

/* Encode one BCM command data word from caller vote inputs and cmd-db aux.
 * Votes above the 14-bit mask are rejected, not truncated/clamped. */
int yudi_rpmh_bcm_vote_encode(uint32_t avg_kbps, uint32_t peak_kbps,
                              uint32_t unit, uint32_t width,
                              uint32_t channels, uint32_t buswidth,
                              uint32_t enable_mask, int commit, int valid,
                              uint32_t *out_data);

/* Parse caller cmd-db, resolve BCM votes, encode commands and drive the
 * caller-described TCS through yudi_rpmh_transport_execute(). Validation
 * failures happen before any transport call and are not retained. Any
 * transport failure after an attempted write retains the adapter. */
int yudi_rpmh_adapter_execute(YudiRpmhAdapter *adapter,
                              const YudiRpmhPlatformData *platform,
                              const YudiRpmhAdapterOps *ops,
                              const YudiRpmhBcmVoteSpec *votes,
                              unsigned vote_count,
                              uint32_t timeout_us,
                              YudiRpmhAdapterResult *result);

#ifdef __cplusplus
}
#endif
#endif
