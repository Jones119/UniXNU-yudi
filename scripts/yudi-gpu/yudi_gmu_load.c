/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gmu_load.h"
#include "yudi_hfi.h"

int yudi_gmu_load_tcm_register(uint32_t reg)
{
    return (reg >= YUDI_GMU_LOAD_ITCM_START &&
            reg < YUDI_GMU_LOAD_ITCM_START + YUDI_GMU_LOAD_TCM_BYTES / 4u) ||
           (reg >= YUDI_GMU_LOAD_DTCM_START &&
            reg < YUDI_GMU_LOAD_DTCM_START + YUDI_GMU_LOAD_TCM_BYTES / 4u);
}

int yudi_gmu_load_tcm_offset(uint32_t reg, uint32_t *offset)
{
    if (!offset || !yudi_gmu_load_tcm_register(reg) ||
        reg < YUDI_GMU_LOAD_GMU_DWORD_BIAS)
        return -1;
    const uint64_t relative = (uint64_t)reg - YUDI_GMU_LOAD_GMU_DWORD_BIAS;
    const uint64_t bytes = relative * 4u;
    if (bytes >= YUDI_GMU_LOAD_GMU_BYTES)
        return -1;
    *offset = (uint32_t)bytes;
    return 0;
}

static int fail(YudiGmuLoadIo *io, int status, uint32_t address)
{
    io->last_failure = status;
    io->last_address = address;
    return status;
}

static int valid(const YudiGmuLoadIo *io)
{
    return io && io->plan && io->mapping && io->bytes &&
           io->physical + io->bytes >= io->physical && io->clean;
}

static int valid_mmio(const YudiGmuLoadIo *io)
{
    return valid(io) && io->read32 && io->write32;
}

static const YudiGmuMemoryBlock *find_block(const YudiGmuLoadIo *io,
                                            unsigned region,
                                            uint32_t address,
                                            uint32_t bytes,
                                            int exact)
{
    const uint64_t end = (uint64_t)address + bytes;
    if (end < address) return NULL;
    for (size_t i = 0; i < io->plan->block_count; ++i) {
        const YudiGmuMemoryBlock *block = &io->plan->blocks[i];
        if (block->region != region) continue;
        if (exact) {
            if (block->iova == address && block->bytes == bytes)
                return block;
        } else if (address >= block->iova &&
                   end <= (uint64_t)block->iova + block->bytes) {
            return block;
        }
    }
    return NULL;
}

int yudi_gmu_load_cpu_range(YudiGmuLoadIo *io, unsigned region,
                            void **cpu, size_t *bytes)
{
    if (!valid(io) || !cpu || !bytes)
        return io ? fail(io, YUDI_GMU_LOAD_ARGUMENT, 0)
                  : YUDI_GMU_LOAD_ARGUMENT;
    for (size_t i = 0; i < io->plan->block_count; ++i) {
        const YudiGmuMemoryBlock *candidate = &io->plan->blocks[i];
        if (candidate->region != region) continue;
        const uint64_t offset = candidate->physical - io->physical;
        if (candidate->physical < io->physical ||
            offset > io->bytes || candidate->bytes > io->bytes - (size_t)offset)
            return fail(io, YUDI_GMU_LOAD_BOUNDS, candidate->iova);
        *cpu = (uint8_t *)io->mapping + (size_t)offset;
        *bytes = candidate->bytes;
        return YUDI_GMU_LOAD_OK;
    }
    return fail(io, YUDI_GMU_LOAD_MAPPING, 0);
}

int yudi_gmu_load_prepare_hfi_log(YudiGmuLoadIo *io)
{
    void *hfi_cpu = NULL;
    size_t hfi_bytes = 0;
    int rc = yudi_gmu_load_cpu_range(io, YUDI_GMU_MEMORY_HFI,
                                     &hfi_cpu, &hfi_bytes);
    if (rc) return rc;
    if (hfi_bytes != YUDI_HFI_MEM_BYTES || !io->clean)
        return fail(io, YUDI_GMU_LOAD_MAPPING, 0);

    const YudiGmuMemoryBlock *hfi = NULL;
    for (size_t i = 0; i < io->plan->block_count; ++i)
        if (io->plan->blocks[i].region == YUDI_GMU_MEMORY_HFI)
            hfi = &io->plan->blocks[i];
    if (!hfi || yudi_hfi_table_init((YudiHfiTable *)hfi_cpu, hfi->iova) ||
        yudi_hfi_table_validate((const YudiHfiTable *)hfi_cpu, hfi->iova))
        return fail(io, YUDI_GMU_LOAD_MAPPING, hfi ? hfi->iova : 0);
    /* Initialize all queue data and alignment padding, not just the table. */
    uint8_t *bytes = (uint8_t *)hfi_cpu;
    for (size_t i = YUDI_HFI_TABLE_BYTES; i < hfi_bytes; ++i) bytes[i] = 0;
    if (io->clean(io->clean_cookie, hfi_cpu, hfi_bytes))
        return fail(io, YUDI_GMU_LOAD_CACHE, hfi->iova);

    void *log_cpu = NULL;
    size_t log_bytes = 0;
    rc = yudi_gmu_load_cpu_range(io, YUDI_GMU_MEMORY_LOG,
                                 &log_cpu, &log_bytes);
    if (rc == YUDI_GMU_LOAD_MAPPING) return YUDI_GMU_LOAD_OK;
    if (rc) return rc;
    if (log_bytes != YUDI_GMU_MEMORY_LOG_BYTES)
        return fail(io, YUDI_GMU_LOAD_MAPPING, 0);
    for (size_t i = 0; i < log_bytes; ++i) ((uint8_t *)log_cpu)[i] = 0;
    if (io->clean(io->clean_cookie, log_cpu, log_bytes))
        return fail(io, YUDI_GMU_LOAD_CACHE, 0);
    return YUDI_GMU_LOAD_OK;
}

int yudi_gmu_load_prealloc(void *cookie, unsigned region, uint32_t address,
                           uint32_t bytes, unsigned persistent)
{
    YudiGmuLoadIo *io = (YudiGmuLoadIo *)cookie;
    if (!valid_mmio(io) || !bytes)
        return io ? fail(io, YUDI_GMU_LOAD_ARGUMENT, address)
                  : YUDI_GMU_LOAD_ARGUMENT;
    const YudiGmuMemoryBlock *block =
        find_block(io, region, address, bytes, 1);
    if (!block || block->persistent != !!persistent)
        return fail(io, YUDI_GMU_LOAD_MAPPING, address);
    ++io->prealloc_calls;
    return YUDI_GMU_LOAD_OK;
}

static int load_dram(YudiGmuLoadIo *io, const YudiGmuMemoryBlock *block,
                     uint32_t address, const void *data, size_t bytes)
{
    const uint64_t source_offset = (uint64_t)address - block->iova;
    const uint64_t target_physical = block->physical + source_offset;
    if (target_physical < io->physical ||
        target_physical - io->physical > io->bytes ||
        bytes > io->bytes - (size_t)(target_physical - io->physical))
        return fail(io, YUDI_GMU_LOAD_BOUNDS, address);

    uint8_t *destination = (uint8_t *)io->mapping +
                            (target_physical - io->physical);
    const uint8_t *source = (const uint8_t *)data;
    for (size_t i = 0; i < bytes; ++i) destination[i] = source[i];
    int rc = io->clean(io->clean_cookie, destination, bytes);
    if (rc) return fail(io, YUDI_GMU_LOAD_CACHE, address);
    ++io->dram_blocks;
    io->dram_bytes += bytes;
    return YUDI_GMU_LOAD_OK;
}

static int load_tcm(YudiGmuLoadIo *io, unsigned region, uint32_t address,
                    const void *data, size_t bytes)
{
    uint32_t base, start;
    if (region != YUDI_GMU_REGION_ITCM && region != YUDI_GMU_REGION_DTCM)
        return fail(io, YUDI_GMU_LOAD_ARGUMENT, address);
    base = region == YUDI_GMU_REGION_ITCM
               ? YUDI_GMU_LOAD_ITCM_BASE : YUDI_GMU_LOAD_DTCM_BASE;
    start = region == YUDI_GMU_REGION_ITCM
                ? YUDI_GMU_LOAD_ITCM_START : YUDI_GMU_LOAD_DTCM_START;

    const uint64_t relative = (uint64_t)address - base;
    const uint64_t end = relative + bytes;
    if (address < base || relative >= YUDI_GMU_LOAD_TCM_BYTES ||
        end > YUDI_GMU_LOAD_TCM_BYTES)
        return fail(io, YUDI_GMU_LOAD_BOUNDS, address);
    if ((address & 3u) || (bytes & 3u) || !bytes)
        return fail(io, YUDI_GMU_LOAD_ARGUMENT, address);

    const uint32_t first = start + (uint32_t)(relative / 4u);
    const uint32_t words = (uint32_t)(bytes / 4u);
    const uint32_t *source = (const uint32_t *)data;
    for (uint32_t i = 0; i < words; ++i) {
        const uint32_t reg = first + i;
        if (io->write32(io->cookie, YUDI_GMU_WINDOW_GMU, reg, source[i]))
            return fail(io, YUDI_GMU_LOAD_MMIO, address + i * 4u);
        ++io->tcm_writes;
        if (io->verify_tcm) {
            uint32_t observed = 0;
            if (io->read32(io->cookie, YUDI_GMU_WINDOW_GMU, reg, &observed))
                return fail(io, YUDI_GMU_LOAD_MMIO, address + i * 4u);
            ++io->tcm_readbacks;
            if (observed != source[i])
                return fail(io, YUDI_GMU_LOAD_VERIFY, address + i * 4u);
        }
    }
    ++io->tcm_blocks;
    io->tcm_bytes += bytes;
    return YUDI_GMU_LOAD_OK;
}

int yudi_gmu_load_block(void *cookie, unsigned region, uint32_t address,
                        const void *data, size_t bytes)
{
    YudiGmuLoadIo *io = (YudiGmuLoadIo *)cookie;
    if (!valid_mmio(io) || !data || !bytes || bytes > UINT32_MAX)
        return io ? fail(io, YUDI_GMU_LOAD_ARGUMENT, address)
                  : YUDI_GMU_LOAD_ARGUMENT;
    io->last_failure = YUDI_GMU_LOAD_OK;
    io->last_address = address;

    if (region == YUDI_GMU_REGION_ITCM ||
        region == YUDI_GMU_REGION_DTCM)
        return load_tcm(io, region, address, data, bytes);

    const YudiGmuMemoryBlock *block =
        find_block(io, region, address, (uint32_t)bytes, 0);
    if (!block) return fail(io, YUDI_GMU_LOAD_MAPPING, address);
    return load_dram(io, block, address, data, bytes);
}
