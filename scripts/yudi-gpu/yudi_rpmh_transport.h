/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host-only RPMh/RSC TCS transport contract.
 *
 * This module owns no MMIO window, no mapping and no hardware address. Every
 * register access goes through caller-supplied ops, and the TCS slot, block
 * base and driver-level register offsets are supplied by the caller in a
 * descriptor. There is deliberately no default TCS index or slot map here.
 *
 * One execute() call drives one caller-selected active TCS:
 *   - verify the TCS reports idle before any write;
 *   - pre-clear with bounded polls: clear the driver wait bit for this TCS,
 *     write CONTROL without TRIGGER and poll CONTROL for an exact full-register
 *     match, write CONTROL without AMC_ENABLE and poll CONTROL for an exact
 *     full-register match, write CMD_ENABLE=0 (written once, not polled), then
 *     write IRQ_CLEAR for this TCS and poll IRQ_STATUS until only this TCS bit
 *     is clear;
 *   - write each command MSGID/ADDR/DATA (one write per field), then write
 *     WAIT_COMPLETE and CMD_ENABLE masks (each written once, not polled);
 *   - write CONTROL=AMC_ENABLE and poll CONTROL until it reads exactly
 *     AMC_ENABLE (a bounded timeout is YUDI_RPMH_ERR_AMC_TIMEOUT), then write
 *     CONTROL=AMC_ENABLE|TRIGGER so AMC is preserved;
 *   - require every enabled command status to show ISSUED|COMPL, the TCS to
 *     report idle, and either an observed busy/incomplete transition or a
 *     fresh IRQ status bit after the pre-clear; a fresh IRQ alone without
 *     every command completing and the TCS idle is never success;
 *   - on success clear command-enable, IRQ and trigger;
 *   - on any failure after the first attempted write, mark the instance
 *     retained and refuse re-entry or re-initialization. A retained result is
 *     not evidence of a clean TCS, a global RSC completion or DDR bandwidth.
 *
 * Pre-write validation and a busy-TCS refusal leave the instance idle and do
 * not count as retained. No function here changes eligibility, stage gates,
 * releases CM3 or touches CM3_SYSRESET.
 *
 * Serialization contract: one YudiRpmhTransport instance must be driven by one
 * caller at a time. The module has no internal lock; true concurrent calls are
 * a data race and outside the contract. A nested call that observes a
 * transport whose execute() is already in progress is rejected with
 * YUDI_RPMH_ERR_REENTRY before any register access; that guard detects
 * re-entry, it does not make cross-thread races safe.
 */
#ifndef YUDI_RPMH_TRANSPORT_H
#define YUDI_RPMH_TRANSPORT_H

#include <stdint.h>

#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RPMH_TRANSPORT_MAGIC 0x59525450u /* "YRTP" */
#define YUDI_RPMH_TRANSPORT_VERSION 1u
#define YUDI_RPMH_MAX_COMMANDS 16u
#define YUDI_RPMH_MAX_POLLS 10000u

/* RPMh command status protocol bits: issued and completed. */
#define YUDI_RPMH_CMD_STATUS_ISSUED (1u << 8)
#define YUDI_RPMH_CMD_STATUS_COMPL (1u << 16)
#define YUDI_RPMH_CMD_STATUS_DONE_MASK \
    (YUDI_RPMH_CMD_STATUS_ISSUED | YUDI_RPMH_CMD_STATUS_COMPL)

enum {
    YUDI_RPMH_OK = 0,
    YUDI_RPMH_ERR_INPUT = -200,
    YUDI_RPMH_ERR_STATE = -201,
    YUDI_RPMH_ERR_TCS = -202,
    YUDI_RPMH_ERR_TCS_BUSY = -203,
    YUDI_RPMH_ERR_IO = -204,
    YUDI_RPMH_ERR_CLEAR_TIMEOUT = -205,
    YUDI_RPMH_ERR_AMC_TIMEOUT = -206,
    YUDI_RPMH_ERR_TIMEOUT = -207,
    YUDI_RPMH_ERR_PARTIAL = -208,
    YUDI_RPMH_ERR_UNCONFIRMED = -209,
    YUDI_RPMH_ERR_CLEANUP = -210,
    YUDI_RPMH_ERR_RETAINED = -211,
    YUDI_RPMH_ERR_REENTRY = -212,
};

/* All callbacks return 0 on success and nonzero on failure. read32 writes the
 * value only on success. barrier orders a preceding write before later reads
 * or writes; now_us returns a monotonic microsecond clock. */
typedef struct {
    void *ctx;
    int (*read32)(void *ctx, uint32_t offset, uint32_t *value);
    int (*write32)(void *ctx, uint32_t offset, uint32_t value);
    int (*barrier)(void *ctx);
    int (*now_us)(void *ctx, uint64_t *now);
    int (*delay_us)(void *ctx, uint32_t us);
} YudiRpmhRegOps;

/* Caller-selected TCS geometry. tcs_bit must equal 1u << tcs_id. The relative
 * register layout inside the TCS block uses the shared yudi RSC constants
 * from yudi_cx_power.h; this descriptor supplies the slot and window offsets. */
typedef struct {
    uint32_t tcs_id;
    uint32_t tcs_bit;
    uint32_t tcs_base;
    uint32_t drv_wait_clear;
    uint32_t drv_irq_status;
    uint32_t drv_irq_clear;
    uint32_t clear_timeout_us;
    uint32_t poll_interval_us;
} YudiRpmhTcsDesc;

typedef struct {
    uint32_t slot;
    uint32_t msgid;
    uint32_t address;
    uint32_t data;
    uint32_t wait_complete;
} YudiRpmhCommand;

typedef struct {
    uint32_t tcs_id;
    uint32_t command_count;
    uint32_t polls;
    uint32_t writes;
    uint32_t wait_mask;
    uint32_t enable_mask;
    uint32_t issued_mask;
    uint32_t complete_mask;
    uint32_t last_control;
    uint32_t last_status;
    uint32_t last_irq_status;
    unsigned progressed;
    unsigned idle_seen;
    unsigned cleanup_complete;
    unsigned retained;
    int error;
} YudiRpmhResult;

typedef enum {
    YUDI_RPMH_STATE_UNINIT = 0,
    YUDI_RPMH_STATE_IDLE = 1,
    YUDI_RPMH_STATE_DONE = 2,
    YUDI_RPMH_STATE_RETAINED = 3,
    /* Execute is in progress on this instance; any re-entry is refused. */
    YUDI_RPMH_STATE_BUSY = 4,
} YudiRpmhState;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    uint32_t reserved;
    YudiRpmhResult last;
} YudiRpmhTransport;

/* Initialize a fresh instance. The caller must zero-initialize the storage
 * before the first init. Re-initializing a retained instance is refused so a
 * failed transaction cannot be laundered into a new attempt. */
int yudi_rpmh_transport_init(YudiRpmhTransport *transport);

/* Execute one caller-described transaction. `timeout_us` bounds the
 * completion wait; descriptor clear_timeout_us bounds each pre-clear/AMC
 * poll. Returns YUDI_RPMH_OK or a negative YUDI_RPMH_ERR_* code. On any
 * failure after the first attempted register write, result->retained is 1,
 * the transport state becomes RETAINED, and later calls return
 * YUDI_RPMH_ERR_RETAINED. */
int yudi_rpmh_transport_execute(YudiRpmhTransport *transport,
                                const YudiRpmhTcsDesc *tcs,
                                const YudiRpmhRegOps *ops,
                                const YudiRpmhCommand *commands,
                                unsigned count,
                                uint32_t timeout_us,
                                YudiRpmhResult *result);

#ifdef __cplusplus
}
#endif
#endif
