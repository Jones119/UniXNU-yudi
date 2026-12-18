/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Read-only platform MMIO backend contract for the stage40 census candidate.
 *
 * This module owns no physical address, no mapping and no ioremap call. Every
 * register access goes through caller-supplied platform ops with offsets
 * relative to an already-mapped read-only window. Addresses, TCS geometry and
 * command-db bytes all come from the platform descriptor supplied by the
 * board/platform binding. No diting or yudi address is built into this code.
 *
 * The census path is strictly read-only: a write request is always refused
 * with BLOCKED and is never forwarded to ops->write32. write32 exists only as
 * a reserved capability field for a future, separately-authorized transport;
 * this contract does not call it.
 *
 * read32 callback protocol:
 *   0                                  value valid
 *   YUDI_RPMH_PLATFORM_READ_ERR_IO     read failed
 *   YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT read timed out
 *   YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL partial/invalid word, value invalid
 * Any nonzero return means the 32-bit value is invalid and must never be
 * reported as hardware zero. A failed callback may still have touched the
 * register window; no retry or write is attempted here.
 */
#ifndef YUDI_RPMH_PLATFORM_H
#define YUDI_RPMH_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RPMH_PLATFORM_ABI_VERSION 1u
#define YUDI_RPMH_PLATFORM_MAX_TCS 16u
#define YUDI_RPMH_PLATFORM_MAX_CELLS 10u

enum {
    YUDI_RPMH_PLATFORM_READ_OK = 0,
    YUDI_RPMH_PLATFORM_READ_ERR_IO = -1,
    YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT = -2,
    YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL = -3,
};

enum {
    YUDI_RPMH_PLATFORM_OK = 0,
    YUDI_RPMH_PLATFORM_ERR_INPUT = -300,
    YUDI_RPMH_PLATFORM_ERR_OPS = -301,
    YUDI_RPMH_PLATFORM_ERR_GEOMETRY = -302,
    YUDI_RPMH_PLATFORM_ERR_TCS = -303,
    YUDI_RPMH_PLATFORM_ERR_BOUNDS = -304,
    YUDI_RPMH_PLATFORM_ERR_IO = -305,
    YUDI_RPMH_PLATFORM_ERR_TIMEOUT = -306,
    YUDI_RPMH_PLATFORM_ERR_PARTIAL = -307,
    YUDI_RPMH_PLATFORM_ERR_BLOCKED = -308,
    YUDI_RPMH_PLATFORM_ERR_CMDB = -309,
};

/* Platform ops. ctx belongs to the platform binding. struct_version must be
 * YUDI_RPMH_PLATFORM_ABI_VERSION and struct_size sizeof(struct). */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    void *ctx;
    int (*read32)(void *ctx, uint32_t offset, uint32_t *value);
    /* Reserved; census code never calls this callback. */
    int (*write32)(void *ctx, uint32_t offset, uint32_t value);
} YudiRpmhPlatformOps;

/* All offsets are relative to the already-mapped window supplied via ops.
 * controller_base and drv_window_base are informational physical-address
 * evidence only; they are never used for mapping or arithmetic.
 *
 * drv_base is an in-window byte offset added before tcs_offset. It is NOT the
 * physical drv_window_base: when ops maps a window starting at the DRV block
 * (the normal yudi stock apps shape), drv_base is 0. A nonzero drv_base means
 * the caller's window origin starts before the DRV sub-block and the whole
 * selected TCS range must still fit inside window_size. The TCS block base is:
 *   tcs_base = drv_base + tcs_offset + tcs_id * tcs_stride
 *
 * tcs_stride must be 4-byte aligned, cover the full TCS block including all
 * 16 command slots and the final CMD_STATUS word (0x16c bytes from block base
 * through the end of slot 15 + CMD_STATUS), and therefore never overlaps the
 * next TCS block. For the yudi stock apps shape (tcs_offset=0xd00,
 * tcs_stride=672, drv_base=0): tcs_base = 0xd00 + tcs_id * 672.
 *
 * command-db bytes are passed directly by the platform binding. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t controller_base;
    uint32_t drv_window_base;
    uint32_t window_size;
    uint32_t drv_base;
    uint32_t tcs_offset;
    uint32_t tcs_stride;
    uint32_t tcs_count;
    uint32_t tcs_ids[YUDI_RPMH_PLATFORM_MAX_TCS];
    uint32_t hw_config_offset;
    uint32_t wait_mask;
    uint32_t cells[YUDI_RPMH_PLATFORM_MAX_CELLS];
    uint32_t cells_count;
    uint8_t rsc_domain;
    uint8_t voter_index;
    uint8_t drv_id;
    uint8_t reserved;
    const uint8_t *cmd_db_bytes;
    size_t cmd_db_len;
} YudiRpmhPlatformDesc;

int yudi_rpmh_platform_validate_ops(const YudiRpmhPlatformOps *ops);
int yudi_rpmh_platform_validate_desc(const YudiRpmhPlatformDesc *desc);

/* Compute the TCS block base for a caller-selected TCS id and verify the
 * whole 16-slot register block (including CMD_STATUS of slot 15) fits inside
 * window_size and does not extend past the next TCS block. */
int yudi_rpmh_platform_tcs_base(const YudiRpmhPlatformDesc *desc,
                                uint32_t tcs_id, uint32_t *base);

/* Read exactly one aligned 32-bit word inside window_size. Never writes and
 * never maps memory. On failure *value is left untouched. */
int yudi_rpmh_platform_read32(const YudiRpmhPlatformOps *ops,
                              const YudiRpmhPlatformDesc *desc,
                              uint32_t offset, uint32_t *value);

/* Read-only census contract: every write request returns BLOCKED. The
 * optional ops->write32 callback is never invoked. */
int yudi_rpmh_platform_write32_blocked(const YudiRpmhPlatformOps *ops,
                                       const YudiRpmhPlatformDesc *desc,
                                       uint32_t offset, uint32_t value);

/* Validate and enumerate platform-supplied command-db bytes through the
 * read-only parser. Fails closed with ERR_CMDB on bad headers or malformed
 * entries; no RPMh request is issued. */
int yudi_rpmh_platform_cmd_db_summary(const uint8_t *bytes, size_t len,
                                      uint32_t *slaves, uint32_t *entries,
                                      uint32_t *bcm_entries);

#ifdef __cplusplus
}
#endif
#endif
