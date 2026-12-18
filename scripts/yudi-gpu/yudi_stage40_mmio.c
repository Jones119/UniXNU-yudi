/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_stage40_mmio.h"

static void mmio_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;

    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static uint32_t window_base(const YudiStage40Geometry *geometry,
                            unsigned window)
{
    return window == YUDI_STAGE40_RSC_WINDOW ? geometry->drv_window_base
                                             : geometry->cmd_db_base;
}

static uint32_t window_size(const YudiStage40Geometry *geometry,
                            unsigned window)
{
    return window == YUDI_STAGE40_RSC_WINDOW ? geometry->drv_window_size
                                             : geometry->cmd_db_size;
}

int yudi_stage40_mmio_open(YudiStage40Mmio *mmio,
                           const YudiStage40Geometry *geometry,
                           const YudiStage40PlatformMap *map)
{
    if (!mmio || !geometry || !map) return YUDI_STAGE40_ERR_INPUT;
    if (map->struct_version != YUDI_STAGE40_PLATFORM_VERSION ||
        map->struct_size != (uint32_t)sizeof(*map))
        return YUDI_STAGE40_ERR_INPUT;
    if (!map->map_read_only || !map->unmap || !map->read32)
        return YUDI_STAGE40_ERR_INPUT;
    if (yudi_stage40_geometry_validate(geometry) != YUDI_STAGE40_OK)
        return YUDI_STAGE40_ERR_GEOMETRY;

    mmio_zero(mmio, sizeof(*mmio));
    mmio->geometry = *geometry;
    mmio->map = *map;
    for (unsigned window = 0; window < YUDI_STAGE40_WINDOW_COUNT; ++window) {
        uint32_t base = window_base(geometry, window);
        uint32_t size = window_size(geometry, window);
        if (mmio->map.map_read_only(mmio->map.ctx, window, base, size) != 0) {
            for (unsigned prior = 0; prior < window; ++prior) {
                if (mmio->open_mask & (1u << prior))
                    mmio->map.unmap(mmio->map.ctx, prior);
            }
            mmio_zero(mmio, sizeof(*mmio));
            return YUDI_STAGE40_ERR_MMIO;
        }
        mmio->open_mask |= (uint8_t)(1u << window);
    }
    mmio->initialized = 1u;
    return YUDI_STAGE40_OK;
}

void yudi_stage40_mmio_close(YudiStage40Mmio *mmio)
{
    if (!mmio) return;
    if (mmio->map.unmap) {
        for (unsigned window = 0; window < YUDI_STAGE40_WINDOW_COUNT; ++window) {
            if (mmio->open_mask & (1u << window))
                mmio->map.unmap(mmio->map.ctx, window);
        }
    }
    mmio_zero(mmio, sizeof(*mmio));
}

int yudi_stage40_mmio_read_ops(YudiStage40Mmio *mmio,
                                YudiStage40ReadOps *out_ops)
{
    if (!mmio || !out_ops || !mmio->initialized)
        return YUDI_STAGE40_ERR_STATE;
    out_ops->read32 = yudi_stage40_mmio_read32;
    out_ops->ctx = mmio;
    return YUDI_STAGE40_OK;
}

int yudi_stage40_mmio_read32(void *ctx, unsigned window, uint32_t offset,
                             uint32_t *value)
{
    YudiStage40Mmio *mmio = (YudiStage40Mmio *)ctx;
    uint32_t tmp = 0;
    uint32_t size;

    if (!mmio || !value) return YUDI_STAGE40_ERR_INPUT;
    /* On any failure below, *value is left untouched: a failed/refused read
     * must never fabricate a zero, stable value or sentinel in the output. */
    if (!mmio->initialized) return YUDI_STAGE40_ERR_STATE;
    if (window >= YUDI_STAGE40_WINDOW_COUNT) return YUDI_STAGE40_ERR_INPUT;
    if ((mmio->open_mask & (1u << window)) == 0u)
        return YUDI_STAGE40_ERR_STATE;
    if ((offset & 3u) != 0u) return YUDI_STAGE40_ERR_MMIO;
    size = window_size(&mmio->geometry, window);
    if ((uint64_t)offset + 4u > (uint64_t)size)
        return YUDI_STAGE40_ERR_MMIO;
    if (!mmio->map.read32 || !mmio->map.ctx)
        return YUDI_STAGE40_ERR_MMIO;
    /* A failed platform read must not fabricate a zero/stable value. Pass a
     * local word and publish it only after the platform reports success. */
    if (mmio->map.read32(mmio->map.ctx, window, offset, &tmp) != 0)
        return YUDI_STAGE40_ERR_MMIO;
    *value = tmp;
    return YUDI_STAGE40_OK;
}

int yudi_stage40_mmio_write32(YudiStage40Mmio *mmio, unsigned window,
                              uint32_t offset, uint32_t value)
{
    (void)mmio;
    (void)window;
    (void)offset;
    (void)value;
    /* No write callback exists in YudiStage40PlatformMap. Any attempted write
     * through this binding is rejected before touching hardware. */
    return YUDI_STAGE40_ERR_WRITE_BLOCKED;
}
