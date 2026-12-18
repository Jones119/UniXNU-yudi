/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 read-only board platform data contract.
 *
 * Converts FDT/ADT/platform-data properties into a validated RSC/command-db
 * geometry. No yudi or diting base address, TCS offset or TCS layout is
 * compiled into this module: every value comes from the supplied platform
 * data. No MMIO is performed here.
 */
#ifndef YUDI_STAGE40_PLATFORM_H
#define YUDI_STAGE40_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_STAGE40_PLATFORM_VERSION 1u
#define YUDI_STAGE40_MAX_TCS 16u
#define YUDI_STAGE40_TCS_CONFIG_CELLS 10u
#define YUDI_STAGE40_RSC_WINDOW 0u
#define YUDI_STAGE40_CMD_DB_WINDOW 1u
#define YUDI_STAGE40_WINDOW_COUNT 2u
#define YUDI_STAGE40_RSC_DEFAULT_WAIT_MASK 3u
/* Conservative upper bound for the command-db reserved-memory window; rejects
 * oversized or untrustworthy platform data before any mapping is attempted. */
#define YUDI_STAGE40_MAX_CMD_DB_SIZE 0x100000u

enum {
    YUDI_STAGE40_OK = 0,
    YUDI_STAGE40_ERR_INPUT = -1,
    YUDI_STAGE40_ERR_GEOMETRY = -2,
    YUDI_STAGE40_ERR_TCS = -3,
    YUDI_STAGE40_ERR_MMIO = -4,
    YUDI_STAGE40_ERR_WRITE_BLOCKED = -5,
    YUDI_STAGE40_ERR_UNSUPPORTED = -6,
    YUDI_STAGE40_ERR_FDT = -7,
    YUDI_STAGE40_ERR_STATE = -8
};

enum {
    YUDI_STAGE40_SOURCE_FDT = 1,
    YUDI_STAGE40_SOURCE_ADT = 2,
    YUDI_STAGE40_SOURCE_PLATFORM_DATA = 3
};

/* Normalized platform data read from FDT/ADT/platform data. reg values are
 * already decoded 32-bit physical addresses and sizes; company properties are
 * the raw 32-bit cells from the platform tree. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t source;
    uint8_t voter_index;
    uint8_t reserved[2];
    uint32_t controller_base;
    uint32_t controller_size;
    uint32_t drv_window_base;
    uint32_t drv_window_size;
    uint32_t cmd_db_base;
    uint32_t cmd_db_size;
    uint32_t drv_id;
    uint32_t tcs_offset;
    uint32_t wait_mask;
    uint32_t tcs_config[YUDI_STAGE40_TCS_CONFIG_CELLS];
} YudiStage40PlatformProperties;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t source;
    uint8_t voter_index;
    uint16_t drv_id;
    uint32_t controller_base;
    uint32_t controller_size;
    uint32_t drv_window_base;
    uint32_t drv_window_size;
    uint32_t cmd_db_base;
    uint32_t cmd_db_size;
    uint32_t tcs_offset;
    uint32_t wait_mask;
    uint32_t tcs_config[YUDI_STAGE40_TCS_CONFIG_CELLS];
    uint32_t total_tcs;
} YudiStage40Geometry;

/* Selector for extracting a normalized RSC + command-db description from a
 * standard flattened device tree (DTB). rsc_match_index selects the platform
 * data voter candidate; it is not an address. */
typedef struct {
    const char *rsc_compatible;
    const char *cmd_db_compatible;
    uint32_t rsc_match_index;
    uint8_t source;
} YudiStage40FdtSelector;

int yudi_stage40_geometry_from_properties(
    const YudiStage40PlatformProperties *properties,
    YudiStage40Geometry *out_geometry);
int yudi_stage40_geometry_validate(const YudiStage40Geometry *geometry);

/* Derive a checked word offset relative to the mapped DRV window. Rejects an
 * illegal TCS index, command index, alignment, arithmetic overflow and offsets
 * outside the platform window. Performs no MMIO. */
int yudi_stage40_tcs_offset(const YudiStage40Geometry *geometry, unsigned tcs,
                            unsigned command, uint32_t reg, uint32_t *out_offset);

/* Parse a standard DTB blob and fill normalized properties. Missing required
 * properties, an out-of-range match index, malformed cells or an ambiguous
 * command-db node fail closed. No addresses are assumed. */
int yudi_stage40_platform_fdt_extract(const void *blob, size_t size,
                                      const YudiStage40FdtSelector *selector,
                                      YudiStage40PlatformProperties *out);

#ifdef __cplusplus
}
#endif
#endif
