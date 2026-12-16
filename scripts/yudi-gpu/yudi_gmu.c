/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gmu.h"
#include "AdrenoFirmware.h"
#include <stdbool.h>

static void zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

#define GMU_FW_INIT_MASK 0x1ffu
#define GMU_FW_INIT_DONE 0x100u
#define GMU_HFI_READY 0x1u
#define GMU_DEVICE_MAGIC 0x59474d55u /* YGMU */
#define GMU_MAX_BLOCKS 32u

static YudiGmuStatus fail(YudiGmuDevice *d, YudiGmuResult *r,
                          YudiGmuStage stage, YudiGmuStatus status,
                          uint32_t reg, uint32_t value)
{
    if (r) {
        r->stage = stage;
        r->last_register = reg;
        r->last_value = value;
    }
    /* A failed write/poll may have left the CM3 or DMA active.  Keep all
     * resources and refuse later phases until an explicit platform quiesce. */
    if (status == YUDI_GMU_IO || status == YUDI_GMU_TIMEOUT ||
        status == YUDI_GMU_FIRMWARE || status == YUDI_GMU_NO_SPACE ||
        status == YUDI_GMU_VERIFY)
        d->poisoned = 1;
    return status;
}

static int valid_ops(const YudiGmuOps *ops, bool with_load)
{
    return ops && ops->read32 && ops->write32 && ops->barrier && ops->wait_us &&
           (!with_load || (ops->load_block && ops->prealloc_block));
}

static YudiGmuStatus write_reg(YudiGmuDevice *d, const YudiGmuOps *ops,
                               YudiGmuResult *r, YudiGmuStage stage,
                               uint32_t reg, uint32_t value)
{
    if (!valid_ops(ops, false))
        return fail(d, r, stage, YUDI_GMU_INVALID, reg, value);
    int rc = ops->write32(ops->cookie, YUDI_GMU_WINDOW_GMU, reg, value);
    if (r) {
        r->stage = stage;
        r->last_register = reg;
        r->last_value = value;
    }
    if (rc) return fail(d, r, stage, YUDI_GMU_IO, reg, value);
    return YUDI_GMU_OK;
}

static YudiGmuStatus poll_bit(YudiGmuDevice *d, const YudiGmuOps *ops,
                              YudiGmuResult *r, YudiGmuStage stage,
                              uint32_t reg, uint32_t mask, uint32_t expected,
                              unsigned count, uint32_t *observed)
{
    uint32_t value = 0;
    if (!count) return fail(d, r, stage, YUDI_GMU_INVALID, reg, 0);
    for (unsigned i = 0; i < count; ++i) {
        int rc = ops->read32(ops->cookie, YUDI_GMU_WINDOW_GMU, reg, &value);
        if (r) {
            r->polls = i + 1;
            r->last_register = reg;
            r->last_value = value;
        }
        if (rc) return fail(d, r, stage, YUDI_GMU_IO, reg, value);
        if ((value & mask) == expected) {
            if (observed) *observed = value;
            return YUDI_GMU_OK;
        }
        ops->wait_us(ops->cookie, 100); /* 100us; count<=1000 ~= stock 100ms. */
    }
    if (observed) *observed = value;
    return fail(d, r, stage, YUDI_GMU_TIMEOUT, reg, value);
}

void yudi_gmu_init(YudiGmuDevice *d)
{
    if (!d) return;
    zero(d, sizeof(*d));
    d->magic = GMU_DEVICE_MAGIC;
}

uint32_t yudi_gmu_prepare_chipid(uint32_t chipid, unsigned gen7_6_0)
{
    if (gen7_6_0) return 0x07060000u;
    /* Stock gen7_gmu_register_config uses two BFI instructions:
     * bits 8..11 -> 12..15 and bits 0..3 -> 8..11. */
    return (chipid & 0xffff0000u) | ((chipid & 0xf00u) << 4) |
           ((chipid & 0xfu) << 8);
}

uint32_t yudi_gmu_prepare_log_value(uint32_t log_iova)
{
    if (!log_iova || (log_iova & 0xfffu)) return UINT32_MAX;
    return (log_iova & 0xfffff000u) | 3u; /* 16 KiB: four 4K units minus one. */
}

static YudiGmuStatus verify_reg(YudiGmuDevice *d, const YudiGmuOps *ops,
                                YudiGmuResult *r, unsigned window,
                                uint32_t reg, uint32_t expected)
{
    uint32_t observed = 0;
    if (ops->read32(ops->cookie, window, reg, &observed))
        return fail(d, r, YUDI_GMU_STAGE_PREPARE, YUDI_GMU_IO, reg, expected);
    if (r) {
        r->last_register = reg;
        r->last_value = observed;
        ++r->prepare_readbacks;
    }
    if (observed != expected)
        return fail(d, r, YUDI_GMU_STAGE_PREPARE, YUDI_GMU_VERIFY,
                    reg, observed);
    return YUDI_GMU_OK;
}

YudiGmuStatus yudi_gmu_prepare(YudiGmuDevice *d, const YudiGmuOps *ops,
                               const YudiGmuConfig *c, YudiGmuResult *r)
{
    if (!d || !c || d->magic != GMU_DEVICE_MAGIC) return YUDI_GMU_INVALID;
    if (d->poisoned) return YUDI_GMU_POISONED;
    if (d->prepared || d->fw_ready || d->hfi_ready) return YUDI_GMU_INVALID;
    /* Preserve firmware/prealloc ownership records across prerequisite
     * failures. Only the result snapshot is cleared. */
    if (r) zero(r, sizeof(*r));
    if (!valid_ops(ops, false) || !c->poll_count || c->poll_count > 1000 ||
        (c->hfi_table_iova & 0xfff) || c->hfi_table_iova > UINT32_MAX ||
        yudi_gmu_prepare_log_value(c->log_iova) == UINT32_MAX)
        return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, YUDI_GMU_INVALID, 0, 0);
    if (!c->prerequisites_ready)
        return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, YUDI_GMU_PREREQUISITE, 0, 0);
    if (!d->firmware_loaded)
        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_INVALID, 0, 0);

    /* Prepare never reconfigures a running CM3 or writes SYSRESET/HFI_INIT.
     * The initial reset check is read-only. */
    uint32_t cm3_reset = 0;
    if (ops->read32(ops->cookie, YUDI_GMU_WINDOW_GMU,
                    YUDI_GMU_CM3_SYSRESET, &cm3_reset))
        return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, YUDI_GMU_IO,
                    YUDI_GMU_CM3_SYSRESET, 0);
    if (r) ++r->prepare_readbacks;
    if (cm3_reset != 1)
        return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE,
                    YUDI_GMU_PREREQUISITE, YUDI_GMU_CM3_SYSRESET, cm3_reset);

    /* Stock captures the retained log write pointer before configuration. */
    uint32_t log_wptr_retention = 0;
    if (ops->read32(ops->cookie, YUDI_GMU_WINDOW_GMU,
                    YUDI_GMU_GENERAL_9, &log_wptr_retention))
        return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, YUDI_GMU_IO,
                    YUDI_GMU_GENERAL_9, 0);
    if (r) ++r->prepare_readbacks;

    typedef struct { unsigned window; uint32_t reg, value; } Write;
    const Write sequence[] = {
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_CM3_FALNEXT_INTF, 1},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_CM3_FAL_INTF, 1},
        /* gen7_6_0-only CX_MRC_GBIF_QOS_CTRL=0x33 is omitted for yudi 703. */
        {YUDI_GMU_WINDOW_CX_MISC, YUDI_GPU_CX_MISC_TCM_RET_CNTL, 1},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_CM3_FW_INIT_RESULT, 0},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_CM3_BOOT_CONFIG, 0x2},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_HFI_QTBL_ADDR,
         (uint32_t)c->hfi_table_iova},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_HFI_QTBL_INFO, 1},
        /* BIT31 | FIELD_PREP(GENMASK(30,18),0x32) |
         * FIELD_PREP(GENMASK(17,0),0x8a0). */
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_AHB_FENCE_RANGE_0, 0x80c808a0u},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_CM3_CFG, 0x4052},
        /* Stock register_config clears the whole GPU GBIF halt word. */
        {YUDI_GMU_WINDOW_GPU, YUDI_GPU_GBIF_HALT, 0},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_GENERAL_9, log_wptr_retention},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_GENERAL_10,
         yudi_gmu_prepare_chipid(c->chipid, c->gen7_6_0)},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_GENERAL_8,
         yudi_gmu_prepare_log_value(c->log_iova)},
        /* gen7_gmu_power_config: disable WB/RB buffers and caches at boot. */
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_SYS_BUS_CONFIG, 0x1},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_ICACHE_CONFIG, 0x1},
        {YUDI_GMU_WINDOW_GMU, YUDI_GMU_DCACHE_CONFIG, 0x1},
    };
    for (size_t i = 0; i < sizeof(sequence) / sizeof(sequence[0]); ++i) {
        const Write *step = &sequence[i];
        int rc = ops->write32(ops->cookie, step->window, step->reg, step->value);
        if (r) {
            r->stage = YUDI_GMU_STAGE_PREPARE;
            r->last_register = step->reg;
            r->last_value = step->value;
        }
        if (rc)
            return fail(d, r, YUDI_GMU_STAGE_PREPARE, YUDI_GMU_IO,
                        step->reg, step->value);
        YudiGmuStatus status = verify_reg(d, ops, r, step->window,
                                          step->reg, step->value);
        if (status != YUDI_GMU_OK) return status;
    }
    /* BCL RMW is conditional on bcl_enabled in stock and is intentionally not
     * synthesized for this device. No IRQ, PDC/RSC, CM3 release or HFI INIT. */
    if (ops->barrier(ops->cookie))
        return fail(d, r, YUDI_GMU_STAGE_PREPARE, YUDI_GMU_IO, 0, 0);
    d->prepared = 1;
    if (r) r->stage = YUDI_GMU_STAGE_PREPARE;
    return YUDI_GMU_OK;
}

static int classify_prealloc(uint32_t address, uint32_t bytes)
{
    struct Region { uint32_t start, size, id; };
    static const struct Region regions[] = {
        {0x00000000, 0x00004000, YUDI_GMU_REGION_ITCM},
        {0x00004000, 0x00ffc000, YUDI_GMU_REGION_CACHE},
        {0x10004000, 0x00004000, YUDI_GMU_REGION_DTCM},
        {0x60000000, 0x20000000, YUDI_GMU_REGION_NONCACHED_KERNEL},
        {0xc0000000, 0x20000000, YUDI_GMU_REGION_NONCACHED_EXTENDED},
    };
    if (!bytes) return -1;
    for (size_t i = 0; i < sizeof(regions) / sizeof(regions[0]); ++i) {
        uint64_t end = (uint64_t)address + bytes;
        if (address >= regions[i].start && end <= (uint64_t)regions[i].start + regions[i].size)
            return (int)regions[i].id;
    }
    /* The gen7 yudi VMA table has no NONCACHED_USER entry. Unknown addresses
     * are invalid, not silently ignored as userspace allocations. */
    return -1;
}

static YudiGmuStatus prealloc_block(YudiGmuDevice *d, const YudiGmuOps *ops,
                                    YudiGmuResult *r, uint32_t address,
                                    uint32_t bytes, uint32_t type)
{
    int region = classify_prealloc(address, bytes);
    if (region < 0)
        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE, address, bytes);
    if (r) r->metadata_blocks++;
    if (region == YUDI_GMU_REGION_ITCM || region == YUDI_GMU_REGION_DTCM ||
        region == YUDI_GMU_REGION_NONCACHED_USER) {
        if (r) r->prealloc_ignored++;
        return YUDI_GMU_OK;
    }
    unsigned persistent = type == YUDI_GMU_BLK_PREALLOC_PERSIST_REQ;
    uint64_t request_end = (uint64_t)address + bytes;
    for (unsigned i = 0; i < d->prealloc_count; ++i) {
        YudiGmuPrealloc *old = &d->prealloc[i];
        uint64_t old_end = (uint64_t)old->address + old->bytes;
        bool contained = old->address <= address && request_end <= old_end;
        bool overlaps = address < old_end && old->address < request_end;
        if (contained && old->region == (uint32_t)region)
            return YUDI_GMU_OK; /* official find_gmu_memdesc containment */
        if (overlaps)
            return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE,
                        address, bytes);
    }
    if (d->prealloc_count >= sizeof(d->prealloc) / sizeof(d->prealloc[0]))
        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_NO_SPACE, address, bytes);
    int rc = ops->prealloc_block(ops->cookie, (unsigned)region, address, bytes, persistent);
    if (rc)
        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_IO, address, (uint32_t)rc);
    YudiGmuPrealloc *entry = &d->prealloc[d->prealloc_count++];
    entry->address = address;
    entry->bytes = bytes;
    entry->region = (uint32_t)region;
    entry->persistent = persistent;
    if (r) r->prealloc_requests++;
    return YUDI_GMU_OK;
}

YudiGmuStatus yudi_gmu_load_firmware(YudiGmuDevice *d, const YudiGmuOps *ops,
                                      const uint8_t *firmware, size_t bytes,
                                      YudiGmuResult *r)
{
    if (!d) return YUDI_GMU_INVALID;
    if (d->magic == GMU_DEVICE_MAGIC && d->poisoned) return YUDI_GMU_POISONED;
    if (d->magic != GMU_DEVICE_MAGIC) return YUDI_GMU_INVALID;
    if (d->firmware_loaded || d->prepared || d->fw_ready || d->hfi_ready)
        return YUDI_GMU_INVALID;
    if (!valid_ops(ops, true)) return YUDI_GMU_INVALID;
    if (r) {
        zero(r, sizeof(*r));
        r->stage = YUDI_GMU_STAGE_FW_LOAD;
    }
    AdrenoFirmwareRegion regions[] = {
        {0x00000000, 0x00004000, YUDI_GMU_REGION_ITCM},
        {0x00004000, 0x00ffc000, YUDI_GMU_REGION_CACHE},
        {0x10004000, 0x00004000, YUDI_GMU_REGION_DTCM},
    };
    static const struct { uint32_t address, bytes; } required[] = {
        {0x00000000, 0x1dc},
        {0x00004000, 0xdcac},
        {0x10007f98, 0x28},
        {0x10007fdc, 0x18},
    };
    static const struct { uint32_t address, bytes, persistent; } required_alloc[] = {
        {0x00004000, 0xdcac, 0},
        {0x00100000, 0x88b0, 0},
        {0x00200000, 0x12a80, 0},
        {0x00300000, 0x6e28, 0},
        {0x60000000, 0x1000, 1},
        {0x60001000, 0x1000, 1},
    };
    bool seen[sizeof(required) / sizeof(required[0])] = {0};
    bool seen_alloc[sizeof(required_alloc) / sizeof(required_alloc[0])] = {0};
    bool has_payload = false;
    AdrenoFirmwareBlock blocks[GMU_MAX_BLOCKS];
    size_t count = 0;
    AdrenoFirmwareResult result = AdrenoFirmwarePlanGmu(firmware, bytes, regions, 3,
                                                        blocks, GMU_MAX_BLOCKS, &count);
    if (result != AdrenoFirmwareSuccess)
        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE, 0, (uint32_t)result);
    /* Pass 1: metadata and validation only. Official firmware places every
     * zero-length block before payload; enforce that order and finish all
     * prealloc before the first payload write. */
    bool payload_started = false;
    for (size_t i = 0; i < count; ++i) {
        if (!blocks[i].bytes) {
            if (payload_started)
                return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE,
                            blocks[i].address, 0);
            if (blocks[i].type == YUDI_GMU_BLK_PREALLOC_REQ ||
                blocks[i].type == YUDI_GMU_BLK_PREALLOC_PERSIST_REQ) {
                int region = classify_prealloc(blocks[i].address, blocks[i].value);
                YudiGmuStatus status = prealloc_block(d, ops, r, blocks[i].address,
                                                      blocks[i].value, blocks[i].type);
                if (status != YUDI_GMU_OK) return status;
                if (region != YUDI_GMU_REGION_ITCM &&
                    region != YUDI_GMU_REGION_DTCM &&
                    region != YUDI_GMU_REGION_NONCACHED_USER) {
                    bool matched = false;
                    unsigned persistent = blocks[i].type == YUDI_GMU_BLK_PREALLOC_PERSIST_REQ;
                    for (size_t q = 0; q < sizeof(required_alloc) / sizeof(required_alloc[0]); ++q) {
                        if (blocks[i].address == required_alloc[q].address &&
                            blocks[i].value == required_alloc[q].bytes &&
                            persistent == required_alloc[q].persistent) {
                            seen_alloc[q] = true;
                            matched = true;
                            break;
                        }
                    }
                    if (!matched)
                        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE,
                                    blocks[i].address, blocks[i].value);
                }
            }
            continue;
        }
        payload_started = true;
        if (blocks[i].payload_offset > bytes ||
            (size_t)blocks[i].bytes > bytes - blocks[i].payload_offset)
            return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE, 0, 0);
        has_payload = true;
        bool allowed = false;
        for (size_t q = 0; q < sizeof(required) / sizeof(required[0]); ++q) {
            if (blocks[i].address == required[q].address &&
                blocks[i].bytes == required[q].bytes) {
                if (seen[q])
                    return fail(d, r, YUDI_GMU_STAGE_FW_LOAD,
                                YUDI_GMU_FIRMWARE, blocks[i].address, blocks[i].bytes);
                seen[q] = true;
                allowed = true;
                break;
            }
        }
        if (!allowed)
            return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE,
                        blocks[i].address, blocks[i].bytes);
    }
    if (has_payload) {
        for (size_t q = 0; q < sizeof(required) / sizeof(required[0]); ++q)
            if (!seen[q])
                return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE,
                            required[q].address, required[q].bytes);
        for (size_t q = 0; q < sizeof(required_alloc) / sizeof(required_alloc[0]); ++q)
            if (!seen_alloc[q])
                return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_FIRMWARE,
                            required_alloc[q].address, required_alloc[q].bytes);
    }
    /* Pass 2: every reservation and structural check has succeeded. */
    for (size_t i = 0; i < count; ++i) {
        if (!blocks[i].bytes) continue;
        int rc = ops->load_block(ops->cookie, blocks[i].region_identifier,
                                 blocks[i].address,
                                 firmware + blocks[i].payload_offset,
                                 (size_t)blocks[i].bytes);
        if (rc)
            return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_IO, 0, (uint32_t)rc);
        if (r) {
            r->loaded_blocks++;
            r->loaded_bytes += (size_t)blocks[i].bytes;
        }
    }
    if (ops->barrier(ops->cookie))
        return fail(d, r, YUDI_GMU_STAGE_FW_LOAD, YUDI_GMU_IO, 0, 0);
    /* Metadata-only retries may finish prealloc, but cannot boot CM3. */
    d->firmware_loaded = has_payload;
    return YUDI_GMU_OK;
}

uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                          const YudiGmuReleaseEvidence *ev,
                                          YudiGmuStatus *out_status)
{
    YudiGmuStatus status = YUDI_GMU_PREREQUISITE;
    uint32_t reason = YUDI_GMU_BLOCK_NONE;

    if (!ev || ev->struct_version != YUDI_GMU_RELEASE_EVIDENCE_VERSION ||
        ev->evidence_size != sizeof(*ev)) {
        reason = YUDI_GMU_BLOCK_ABI;
        goto done;
    }
    if (!want || !want->session_id || !want->boot_session_generation ||
        !want->minimum_read_sequence) {
        reason = YUDI_GMU_BLOCK_SESSION;
        goto done;
    }
    if (!ev->session_id || ev->session_id != want->session_id ||
        !ev->boot_session_generation ||
        ev->boot_session_generation != want->boot_session_generation ||
        !ev->read_sequence || ev->read_sequence < want->minimum_read_sequence ||
        ev->memory_session_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_SESSION;
        goto done;
    }
    if (!ev->software_ledger_generation ||
        !ev->observed_software_generation || !ev->generation_before ||
        !ev->generation_after || !ev->topology_revision ||
        ev->observed_software_generation != ev->software_ledger_generation ||
        ev->software_ledger_generation != want->software_ledger_generation ||
        ev->generation_before != ev->software_ledger_generation ||
        ev->generation_after != ev->generation_before ||
        ev->topology_revision != want->topology_revision) {
        reason = YUDI_GMU_BLOCK_GENERATION;
        status = YUDI_GMU_IO;
        goto done;
    }
    if (ev->writer_registry_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_WRITERS;
        goto done;
    }
    if (!ev->lease_id) {
        reason = YUDI_GMU_BLOCK_WRITERS;
        goto done;
    }
    if (ev->tcs_lease_state != YUDI_GMU_EVIDENCE_LEASED) {
        reason = YUDI_GMU_BLOCK_WRITERS;
        status = YUDI_GMU_IO;
        goto done;
    }
    if (ev->ddr_state != YUDI_GMU_DDR_STATE_COMPLETE) {
        reason = YUDI_GMU_BLOCK_DDR;
        if (ev->ddr_state == YUDI_GMU_DDR_STATE_REJECTED) {
            status = YUDI_GMU_PREREQUISITE;
        } else if (ev->ddr_state == YUDI_GMU_DDR_STATE_FAILED) {
            status = YUDI_GMU_IO;
        } else if (ev->ddr_state != YUDI_GMU_DDR_STATE_NOT_RUN) {
            status = YUDI_GMU_TIMEOUT;
        }
        goto done;
    }
    if (ev->transport_state != YUDI_GMU_TRANSPORT_COMPLETE) {
        reason = YUDI_GMU_BLOCK_TRANSPORT;
        if (ev->transport_state != YUDI_GMU_TRANSPORT_NOT_RUN)
            status = YUDI_GMU_IO;
        goto done;
    }
    if (ev->cleanup_state != YUDI_GMU_CLEANUP_COMPLETE) {
        reason = YUDI_GMU_BLOCK_CLEANUP;
        if (ev->cleanup_state != YUDI_GMU_CLEANUP_NOT_RUN)
            status = YUDI_GMU_IO;
        goto done;
    }
    if (ev->pdc_aop_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->gbif_halt_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->clock_reset_state != YUDI_GMU_EVIDENCE_VERIFIED ||
        ev->smmu_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
        goto done;
    }
    if (ev->firmware_prealloc_state != YUDI_GMU_EVIDENCE_VERIFIED)
        reason = YUDI_GMU_BLOCK_FIRMWARE;

done:
    if (out_status) *out_status = status;
    return reason;
}

static YudiGmuStatus release_and_wait_fw_init(YudiGmuDevice *d,
                                               const YudiGmuOps *ops,
                                               unsigned poll_count,
                                               YudiGmuResult *r)
{
    if (r) r->cm3_release_attempted = 1;
    YudiGmuStatus status = write_reg(d, ops, r, YUDI_GMU_STAGE_FW_INIT,
                                     YUDI_GMU_CM3_SYSRESET, 0);
    if (status != YUDI_GMU_OK) return status;
    if (ops->barrier(ops->cookie))
        return fail(d, r, YUDI_GMU_STAGE_FW_INIT, YUDI_GMU_IO,
                    YUDI_GMU_CM3_SYSRESET, 0);
    uint32_t result = 0;
    status = poll_bit(d, ops, r, YUDI_GMU_STAGE_FW_INIT,
                      YUDI_GMU_CM3_FW_INIT_RESULT, GMU_FW_INIT_MASK,
                      GMU_FW_INIT_DONE, poll_count, &result);
    if (r) r->fw_init_result = result;
    if (status == YUDI_GMU_OK) d->fw_ready = 1;
    return status;
}

YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r)
{
    YudiGmuStatus evidence_status = YUDI_GMU_PREREQUISITE;
    uint32_t reason = yudi_gmu_release_evidence_check(want, ev,
                                                        &evidence_status);

    if (!d || d->magic != GMU_DEVICE_MAGIC) return YUDI_GMU_INVALID;
    if (r) {
        r->polls = 0;
        r->cm3_release_attempted = 0;
        r->release_blocked = 0;
        r->release_reason = YUDI_GMU_BLOCK_NONE;
    }
    if (reason != YUDI_GMU_BLOCK_NONE) {
        if (r) {
            r->stage = YUDI_GMU_STAGE_PREREQUISITE;
            r->release_blocked = 1;
            r->release_reason = reason;
        }
        /* Once a request may have been submitted, preserve all resources. */
        if (evidence_status != YUDI_GMU_PREREQUISITE) d->poisoned = 1;
        return evidence_status;
    }
    if (d->poisoned) return YUDI_GMU_POISONED;
    if (!d->prepared || !d->firmware_loaded || !poll_count ||
        poll_count > 1000 || !valid_ops(ops, false))
        return YUDI_GMU_INVALID;
    if (d->fw_ready) return YUDI_GMU_OK;

    struct StartRead { uint32_t reg, expected, value; };
    struct StartRead reads[] = {
        { YUDI_GMU_CM3_SYSRESET, 1, 0 },
        { YUDI_GMU_CM3_FW_INIT_RESULT, 0, 0 },
        { YUDI_GMU_HFI_CTRL_INIT, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(reads) / sizeof(reads[0]); ++i) {
        if (ops->read32(ops->cookie, YUDI_GMU_WINDOW_GMU,
                        reads[i].reg, &reads[i].value))
            return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, YUDI_GMU_IO,
                        reads[i].reg, reads[i].value);
        if (reads[i].value != reads[i].expected)
            return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE,
                        YUDI_GMU_PREREQUISITE, reads[i].reg, reads[i].value);
    }
    return release_and_wait_fw_init(d, ops, poll_count, r);
}

YudiGmuStatus yudi_gmu_start(YudiGmuDevice *d, const YudiGmuOps *ops,
                             uint32_t ddr_ib_kbps, unsigned poll_count,
                             YudiGmuResult *r)
{
    if (!d || d->magic != GMU_DEVICE_MAGIC) return YUDI_GMU_INVALID;
    if (d->poisoned) return YUDI_GMU_POISONED;
    if (d->fw_ready) return YUDI_GMU_OK; /* never reset a running CM3 twice */
    if (!d->prepared || !ddr_ib_kbps || !poll_count || poll_count > 1000 ||
        !valid_ops(ops, false) || !ops->ddr_commit)
        return YUDI_GMU_INVALID;
    if (r) r->polls = 0;

    struct StartRead { uint32_t reg, expected, value; };
    struct StartRead reads[] = {
        { YUDI_GMU_CM3_SYSRESET, 1, 0 },
        { YUDI_GMU_CM3_FW_INIT_RESULT, 0, 0 },
        { YUDI_GMU_HFI_CTRL_INIT, 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(reads) / sizeof(reads[0]); ++i) {
        if (ops->read32(ops->cookie, YUDI_GMU_WINDOW_GMU,
                        reads[i].reg, &reads[i].value))
            return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, YUDI_GMU_IO,
                         reads[i].reg, reads[i].value);
        if (reads[i].value != reads[i].expected)
            return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE,
                        YUDI_GMU_PREREQUISITE, reads[i].reg, reads[i].value);
    }

    /* This is deliberately after the fresh-state reads and before the only
     * CM3 release write. The callback owns the real ICC/RPMh transfer and
     * must not report success for an unimplemented or pending request. */
    int ddr_rc = ops->ddr_commit(ops->cookie, ddr_ib_kbps);
    if (r) {
        r->ddr_commit_called = 1;
        r->ddr_commit_result = ddr_rc;
    }
    if (ddr_rc) {
        /* A deterministic pre-submit rejection leaves no outstanding vote and
         * no active CM3, so preserve the session for a prerequisite fix. */
        if (ddr_rc == YUDI_GMU_DDR_REJECTED) {
            if (r) {
                r->stage = YUDI_GMU_STAGE_PREREQUISITE;
                r->last_register = 0;
                r->last_value = (uint32_t)ddr_rc;
            }
            return YUDI_GMU_PREREQUISITE;
        }
        YudiGmuStatus commit_status =
            (ddr_rc == YUDI_GMU_DDR_PENDING || ddr_rc == YUDI_GMU_DDR_TIMEOUT)
                ? YUDI_GMU_TIMEOUT : YUDI_GMU_IO;
        return fail(d, r, YUDI_GMU_STAGE_PREREQUISITE, commit_status,
                    0, (uint32_t)ddr_rc);
    }

    YudiGmuStatus status = write_reg(d, ops, r, YUDI_GMU_STAGE_FW_INIT,
                                     YUDI_GMU_CM3_SYSRESET, 0);
    if (status != YUDI_GMU_OK) return status;
    if (ops->barrier(ops->cookie))
        return fail(d, r, YUDI_GMU_STAGE_FW_INIT, YUDI_GMU_IO,
                    YUDI_GMU_CM3_SYSRESET, 0);
    uint32_t result = 0;
    status = poll_bit(d, ops, r, YUDI_GMU_STAGE_FW_INIT,
                      YUDI_GMU_CM3_FW_INIT_RESULT, GMU_FW_INIT_MASK,
                      GMU_FW_INIT_DONE, poll_count, &result);
    if (r) r->fw_init_result = result;
    if (status == YUDI_GMU_OK) d->fw_ready = 1;
    return status;
}

YudiGmuStatus yudi_gmu_start_hfi(YudiGmuDevice *d, const YudiGmuOps *ops,
                                 unsigned poll_count, YudiGmuResult *r)
{
    if (!d || d->magic != GMU_DEVICE_MAGIC) return YUDI_GMU_INVALID;
    if (d->poisoned) return YUDI_GMU_POISONED;
    if (d->hfi_ready) return YUDI_GMU_OK; /* INIT is a one-time transition */
    if (!d->fw_ready || !poll_count || poll_count > 1000 || !valid_ops(ops, false))
        return YUDI_GMU_INVALID;
    if (r) r->polls = 0;
    YudiGmuStatus status = write_reg(d, ops, r, YUDI_GMU_STAGE_HFI,
                                     YUDI_GMU_HFI_CTRL_INIT, 1);
    if (status != YUDI_GMU_OK) return status;
    uint32_t result = 0;
    status = poll_bit(d, ops, r, YUDI_GMU_STAGE_HFI_STATUS,
                      YUDI_GMU_HFI_CTRL_STATUS, GMU_HFI_READY,
                      GMU_HFI_READY, poll_count, &result);
    if (r) {
        r->hfi_status = result;
        if (status == YUDI_GMU_OK) r->stage = YUDI_GMU_STAGE_HFI;
    }
    if (status == YUDI_GMU_OK) d->hfi_ready = 1;
    return status;
}
