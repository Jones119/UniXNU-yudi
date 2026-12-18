/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage40 read-only RSC/command-db MMIO binding.
 *
 * The census path only receives YudiStage40ReadOps, which has a read32
 * callback and no write member. Any write attempt through this module is
 * rejected with YUDI_STAGE40_ERR_WRITE_BLOCKED before touching a platform map.
 */
#ifndef YUDI_STAGE40_MMIO_H
#define YUDI_STAGE40_MMIO_H

#include <stdint.h>

#include "yudi_stage40_platform.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Platform mapping adapter supplied by the XNU/UniXNU glue. map_read_only must
 * create a read-only mapping (for example kIOMapReadOnly) for exactly the
 * geometry window; read32 receives an aligned offset relative to that window.
 * There is intentionally no write callback. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    void *ctx;
    int (*map_read_only)(void *ctx, unsigned window, uint32_t base,
                         uint32_t size);
    void (*unmap)(void *ctx, unsigned window);
    int (*read32)(void *ctx, unsigned window, uint32_t offset, uint32_t *value);
} YudiStage40PlatformMap;

/* Ops passed to the S0 read-only census. Only read32 exists. */
typedef struct {
    int (*read32)(void *ctx, unsigned window, uint32_t offset, uint32_t *value);
    void *ctx;
} YudiStage40ReadOps;

typedef struct {
    YudiStage40Geometry geometry;
    YudiStage40PlatformMap map;
    uint8_t open_mask;
    uint8_t initialized;
    uint8_t reserved[2];
} YudiStage40Mmio;

int yudi_stage40_mmio_open(YudiStage40Mmio *mmio,
                           const YudiStage40Geometry *geometry,
                           const YudiStage40PlatformMap *map);
void yudi_stage40_mmio_close(YudiStage40Mmio *mmio);
int yudi_stage40_mmio_read_ops(YudiStage40Mmio *mmio,
                                YudiStage40ReadOps *out_ops);
/* Read one aligned 32-bit word. On success writes *value and returns
 * YUDI_STAGE40_OK; on any failure *value is untouched and the return code is
 * non-zero (no fabricated zero/stable value or sentinel). */
int yudi_stage40_mmio_read32(void *ctx, unsigned window, uint32_t offset,
                             uint32_t *value);

/* Explicit write-attempt guard. Always returns
 * YUDI_STAGE40_ERR_WRITE_BLOCKED and performs no map callback or register
 * access. The census ops above do not expose this function. */
int yudi_stage40_mmio_write32(YudiStage40Mmio *mmio, unsigned window,
                              uint32_t offset, uint32_t value);

#ifdef __cplusplus
}
#endif
#endif
