/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_rpmh_platform.h"

#include "yudi_cmd_db.h"
#include "yudi_cx_power.h"

static void clear_bytes(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int range_fits(uint64_t offset, uint64_t length, uint32_t size)
{
    return offset <= (uint64_t)size &&
           length <= (uint64_t)size - offset;
}

int yudi_rpmh_platform_validate_ops(const YudiRpmhPlatformOps *ops)
{
    if (!ops) return YUDI_RPMH_PLATFORM_ERR_OPS;
    if (ops->struct_version != YUDI_RPMH_PLATFORM_ABI_VERSION ||
        ops->struct_size != (uint32_t)sizeof(*ops))
        return YUDI_RPMH_PLATFORM_ERR_OPS;
    if (!ops->read32) return YUDI_RPMH_PLATFORM_ERR_OPS;
    return YUDI_RPMH_PLATFORM_OK;
}

static int descriptor_tcs_base(const YudiRpmhPlatformDesc *desc,
                               uint32_t tcs_id, uint64_t *base)
{
    uint64_t value;
    if (!desc || !base || tcs_id >= 32u)
        return YUDI_RPMH_PLATFORM_ERR_TCS;
    value = (uint64_t)desc->drv_base + desc->tcs_offset +
            (uint64_t)tcs_id * desc->tcs_stride;
    if (value > UINT32_MAX) return YUDI_RPMH_PLATFORM_ERR_TCS;
    *base = value;
    return YUDI_RPMH_PLATFORM_OK;
}

static uint32_t tcs_block_bytes(void)
{
    /* Word at slot 15 + CMD_STATUS must be fully covered. */
    return YUDI_RSC_CMD_STATUS +
           (YUDI_RPMH_PLATFORM_MAX_TCS - 1u) * YUDI_RSC_CMD_STRIDE + 4u;
}

static int tcs_block_fits(const YudiRpmhPlatformDesc *desc, uint32_t tcs_id)
{
    uint64_t base = 0;
    uint64_t end;
    if (descriptor_tcs_base(desc, tcs_id, &base) != YUDI_RPMH_PLATFORM_OK)
        return 0;
    if ((base & 3u) != 0) return 0;
    end = base + tcs_block_bytes();
    if (end > UINT32_MAX) return 0;
    if (!range_fits(base, end - base, desc->window_size)) return 0;
    return 1;
}

int yudi_rpmh_platform_validate_desc(const YudiRpmhPlatformDesc *desc)
{
    uint64_t seen = 0;
    if (!desc) return YUDI_RPMH_PLATFORM_ERR_INPUT;
    if (desc->struct_version != YUDI_RPMH_PLATFORM_ABI_VERSION ||
        desc->struct_size != (uint32_t)sizeof(*desc))
        return YUDI_RPMH_PLATFORM_ERR_INPUT;
    if (desc->window_size < 4u) return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if ((desc->drv_base & 3u) || (desc->tcs_offset & 3u) ||
        (desc->hw_config_offset & 3u))
        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (!desc->tcs_stride || (desc->tcs_stride & 3u))
        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    /* A TCS block is tcs_block_bytes() long; a shorter stride would let the
     * next TCS overlap this TCS command array. */
    if (desc->tcs_stride < tcs_block_bytes())
        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (desc->tcs_count == 0u ||
        desc->tcs_count > YUDI_RPMH_PLATFORM_MAX_TCS)
        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (desc->cells_count != YUDI_RPMH_PLATFORM_MAX_CELLS)
        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (desc->wait_mask > 7u) return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (desc->drv_id > 3u) return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (desc->rsc_domain > 1u || desc->voter_index > 1u)
        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;
    if (!range_fits(desc->hw_config_offset, 4u, desc->window_size))
        return YUDI_RPMH_PLATFORM_ERR_BOUNDS;

    for (uint32_t i = 0; i < desc->tcs_count; ++i) {
        uint32_t id = desc->tcs_ids[i];
        uint64_t bit;
        /* Reject ids outside the 32-slot TCS map before shifting. The 64-bit
         * constant keeps 1ull << id defined for any surviving shift site and
         * never folds a 32-bit out-of-range shift into a duplicate bit. */
        if (id >= 32u) return YUDI_RPMH_PLATFORM_ERR_TCS;
        bit = 1ull << id;
        if (seen & bit) return YUDI_RPMH_PLATFORM_ERR_TCS;
        seen |= bit;
        if (!tcs_block_fits(desc, id))
            return YUDI_RPMH_PLATFORM_ERR_BOUNDS;
    }
    return YUDI_RPMH_PLATFORM_OK;
}

int yudi_rpmh_platform_tcs_base(const YudiRpmhPlatformDesc *desc,
                                uint32_t tcs_id, uint32_t *base)
{
    uint64_t value = 0;
    int rc;
    if (!desc || !base) return YUDI_RPMH_PLATFORM_ERR_INPUT;
    rc = descriptor_tcs_base(desc, tcs_id, &value);
    if (rc != YUDI_RPMH_PLATFORM_OK) return rc;
    if (!tcs_block_fits(desc, tcs_id))
        return YUDI_RPMH_PLATFORM_ERR_BOUNDS;
    *base = (uint32_t)value;
    return YUDI_RPMH_PLATFORM_OK;
}

int yudi_rpmh_platform_read32(const YudiRpmhPlatformOps *ops,
                              const YudiRpmhPlatformDesc *desc,
                              uint32_t offset, uint32_t *value)
{
    uint32_t observed = 0;
    int rc;
    if (!value) return YUDI_RPMH_PLATFORM_ERR_INPUT;
    rc = yudi_rpmh_platform_validate_ops(ops);
    if (rc != YUDI_RPMH_PLATFORM_OK) return rc;
    rc = yudi_rpmh_platform_validate_desc(desc);
    if (rc != YUDI_RPMH_PLATFORM_OK) return rc;
    if ((offset & 3u) != 0u ||
        !range_fits(offset, 4u, desc->window_size))
        return YUDI_RPMH_PLATFORM_ERR_BOUNDS;
    rc = ops->read32(ops->ctx, offset, &observed);
    if (rc == YUDI_RPMH_PLATFORM_READ_OK) {
        *value = observed;
        return YUDI_RPMH_PLATFORM_OK;
    }
    if (rc == YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT)
        return YUDI_RPMH_PLATFORM_ERR_TIMEOUT;
    if (rc == YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL)
        return YUDI_RPMH_PLATFORM_ERR_PARTIAL;
    return YUDI_RPMH_PLATFORM_ERR_IO;
}

int yudi_rpmh_platform_write32_blocked(const YudiRpmhPlatformOps *ops,
                                       const YudiRpmhPlatformDesc *desc,
                                       uint32_t offset, uint32_t value)
{
    /* Never forward a write request in the read-only census contract. */
    (void)ops;
    (void)desc;
    (void)offset;
    (void)value;
    return YUDI_RPMH_PLATFORM_ERR_BLOCKED;
}

int yudi_rpmh_platform_cmd_db_summary(const uint8_t *bytes, size_t len,
                                      uint32_t *slaves, uint32_t *entries,
                                      uint32_t *bcm_entries)
{
    YudiCmdDb db;
    uint32_t slave_count = 0, entry_count = 0, bcm_count = 0;
    int rc;
    if (!bytes || !len) return YUDI_RPMH_PLATFORM_ERR_CMDB;
    clear_bytes(&db, sizeof(db));
    rc = yudi_cmd_db_init(&db, bytes, len);
    if (rc != 0) return YUDI_RPMH_PLATFORM_ERR_CMDB;
    for (unsigned si = 0; si < YUDI_CMD_DB_SLAVES; ++si) {
        YudiCmdDbSlave slave;
        clear_bytes(&slave, sizeof(slave));
        if (yudi_cmd_db_slave(&db, si, &slave) != 0) break;
        ++slave_count;
        for (unsigned ei = 0; ei < slave.count; ++ei) {
            YudiCmdDbEntry entry;
            clear_bytes(&entry, sizeof(entry));
            rc = yudi_cmd_db_resource(&db, si, ei, &entry);
            if (rc == -1) break;
            if (rc != 0) return YUDI_RPMH_PLATFORM_ERR_CMDB;
            ++entry_count;
            if (entry.slave == YUDI_CMD_DB_BCM) ++bcm_count;
        }
    }
    if (slaves) *slaves = slave_count;
    if (entries) *entries = entry_count;
    if (bcm_entries) *bcm_entries = bcm_count;
    return YUDI_RPMH_PLATFORM_OK;
}
