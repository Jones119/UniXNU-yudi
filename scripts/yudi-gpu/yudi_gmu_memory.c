/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gmu_memory.h"

#include <stdbool.h>

#include "AdrenoFirmware.h"
#include "ArmSmmu4K.h"
#include "yudi_gmu.h"
#include "yudi_gmu_platform.h"
#include "yudi_hfi.h"

#define YUDI_GMU_MEMORY_PAGE 4096u
#define YUDI_GMU_MEMORY_PAGE_MASK (YUDI_GMU_MEMORY_PAGE - 1u)
#define YUDI_GMU_MEMORY_MAX_BLOCKS_FIRMWARE 32u

/* Offline planner: this only reads the firmware byte array and writes the
 * caller's table pool.  No window, register or DMA ownership is touched. */

static void zero_bytes(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int round_page(uint32_t bytes, uint32_t *rounded)
{
    if (!bytes || !rounded) return -1;
    if (bytes > UINT32_MAX - YUDI_GMU_MEMORY_PAGE_MASK) return -1;
    const uint32_t value = (bytes + YUDI_GMU_MEMORY_PAGE_MASK) &
                           ~YUDI_GMU_MEMORY_PAGE_MASK;
    if (value < bytes) return -1;
    *rounded = value;
    return 0;
}

static int spans_overlap(uint32_t first, uint32_t first_bytes,
                         uint32_t second, uint32_t second_bytes)
{
    const uint64_t first_end = (uint64_t)first + first_bytes;
    const uint64_t second_end = (uint64_t)second + second_bytes;
    return first < second_end && second < first_end;
}

static int find_prealloc(const YudiGmuMemoryPlan *plan, uint32_t address,
                         uint32_t bytes, uint32_t region)
{
    const uint64_t end = (uint64_t)address + bytes;
    for (size_t i = 0; i < plan->block_count; ++i) {
        const YudiGmuMemoryBlock *block = &plan->blocks[i];
        if (block->region != region) continue;
        if (address >= block->iova &&
            end <= (uint64_t)block->iova + block->bytes)
            return (int)i;
    }
    return -1;
}

static int insert_block(YudiGmuMemoryPlan *plan, uint32_t iova, uint32_t bytes,
                        uint32_t region, uint32_t persistent)
{
    uint32_t mapped = 0;
    if (!plan || !bytes || (iova & YUDI_GMU_MEMORY_PAGE_MASK) ||
        round_page(bytes, &mapped))
        return -1;
    if (plan->block_count >= YUDI_GMU_MEMORY_MAX_BLOCKS) return -1;
    size_t position = 0;
    while (position < plan->block_count &&
           plan->blocks[position].iova < iova)
        ++position;
    if (position < plan->block_count &&
        plan->blocks[position].iova == iova)
        return -1;
    for (size_t i = 0; i < plan->block_count; ++i) {
        if (spans_overlap(iova, mapped, plan->blocks[i].iova,
                          plan->blocks[i].mapped_bytes))
            return -1;
    }
    for (size_t i = plan->block_count; i > position; --i)
        plan->blocks[i] = plan->blocks[i - 1];
    YudiGmuMemoryBlock *block = &plan->blocks[position];
    block->iova = iova;
    block->bytes = bytes;
    block->mapped_bytes = mapped;
    block->physical = 0;
    block->region = region;
    block->persistent = persistent;
    ++plan->block_count;
    return 0;
}

static int add_firmware_blocks(YudiGmuMemoryPlan *plan, const uint8_t *firmware,
                               size_t firmware_bytes)
{
    AdrenoFirmwareRegion regions[] = {
        {0x00000000u, 0x00004000u, YUDI_GMU_REGION_ITCM},
        {0x00004000u, 0x00ffc000u, YUDI_GMU_REGION_CACHE},
        {0x10004000u, 0x00004000u, YUDI_GMU_REGION_DTCM},
        {0x60000000u, 0x20000000u, YUDI_GMU_REGION_NONCACHED_KERNEL},
        {0xc0000000u, 0x20000000u, YUDI_GMU_REGION_NONCACHED_EXTENDED},
    };
    AdrenoFirmwareBlock blocks[YUDI_GMU_MEMORY_MAX_BLOCKS_FIRMWARE];
    size_t count = 0;

    if (AdrenoFirmwarePlanGmu(firmware, firmware_bytes, regions,
                              sizeof(regions) / sizeof(regions[0]), blocks,
                              sizeof(blocks) / sizeof(blocks[0]),
                              &count) != AdrenoFirmwareSuccess)
        return YUDI_GMU_MEMORY_FIRMWARE;

    /* Metadata first: zero-length prealloc requests reserve GMU VA. */
    for (size_t i = 0; i < count; ++i) {
        const AdrenoFirmwareBlock *block = &blocks[i];
        if (block->bytes) continue;
        if (block->type != YUDI_GMU_BLK_PREALLOC_REQ &&
            block->type != YUDI_GMU_BLK_PREALLOC_PERSIST_REQ)
            continue;
        const int region = yudi_gmu_platform_classify(block->address,
                                                      block->value);
        if (region < 0) return YUDI_GMU_MEMORY_FIRMWARE;
        if (region == YUDI_GMU_REGION_ITCM ||
            region == YUDI_GMU_REGION_DTCM ||
            region == YUDI_GMU_REGION_NONCACHED_USER)
            continue;
        if (find_prealloc(plan, block->address, block->value,
                          (uint32_t)region) >= 0)
            continue;
        if (insert_block(plan, block->address, block->value,
                         (uint32_t)region,
                         block->type == YUDI_GMU_BLK_PREALLOC_PERSIST_REQ) < 0)
            return YUDI_GMU_MEMORY_FIRMWARE;
    }

    /* Payloads must be backed by a reservation in the same GMU region.  ITCM
     * and DTCM payloads are written through the CM3 TCM windows, never the
     * SMMU. */
    for (size_t i = 0; i < count; ++i) {
        const AdrenoFirmwareBlock *block = &blocks[i];
        if (!block->bytes) continue;
        if (block->payload_offset > firmware_bytes ||
            (size_t)block->bytes > firmware_bytes - block->payload_offset)
            return YUDI_GMU_MEMORY_FIRMWARE;
        if (block->region_identifier == YUDI_GMU_REGION_ITCM ||
            block->region_identifier == YUDI_GMU_REGION_DTCM)
            continue;
        if (find_prealloc(plan, block->address, block->bytes,
                          block->region_identifier) < 0)
            return YUDI_GMU_MEMORY_FIRMWARE;
    }
    return YUDI_GMU_MEMORY_OK;
}

static int assign_physical(YudiGmuMemoryPlan *plan,
                           const YudiGmuMemoryConfig *config)
{
    uint64_t next = config->backing_base;
    uint64_t leaves = 0;
    const uint64_t output_limit = UINT64_C(1) << config->output_bits;
    const uint64_t input_limit = UINT64_C(1) << config->input_bits;

    if (config->backing_limit > output_limit ||
        config->backing_base > config->backing_limit)
        return YUDI_GMU_MEMORY_LAYOUT;
    for (size_t i = 0; i < plan->block_count; ++i) {
        YudiGmuMemoryBlock *block = &plan->blocks[i];
        if ((uint64_t)block->iova + block->mapped_bytes > input_limit)
            return YUDI_GMU_MEMORY_LAYOUT;
        if (next > output_limit ||
            next + block->mapped_bytes > output_limit)
            return YUDI_GMU_MEMORY_LAYOUT;
        block->physical = next;
        next += block->mapped_bytes;
        leaves += block->mapped_bytes / YUDI_GMU_MEMORY_PAGE;
    }
    if (next > config->backing_limit) return YUDI_GMU_MEMORY_LAYOUT;
    plan->backing_end = next;
    plan->leaf_pages = (size_t)leaves;
    return YUDI_GMU_MEMORY_OK;
}

int yudi_gmu_memory_plan(const uint8_t *firmware, size_t firmware_bytes,
                         const YudiGmuMemoryConfig *config, uint64_t *tables,
                         size_t table_capacity_pages, YudiGmuMemoryPlan *plan)
{
    if (!plan) return YUDI_GMU_MEMORY_INVALID;
    zero_bytes(plan, sizeof(*plan));
    if (!firmware || !firmware_bytes || !config || !tables ||
        !table_capacity_pages || ((uintptr_t)tables & 7) ||
        (config->backing_base & YUDI_GMU_MEMORY_PAGE_MASK) ||
        (config->backing_limit & YUDI_GMU_MEMORY_PAGE_MASK) ||
        config->backing_limit <= config->backing_base ||
        (config->table_physical & YUDI_GMU_MEMORY_PAGE_MASK) ||
        (config->hfi_iova & YUDI_GMU_MEMORY_PAGE_MASK) ||
        (config->log_iova && (config->log_iova & YUDI_GMU_MEMORY_PAGE_MASK)) ||
        config->input_bits < 32 || config->input_bits > 48 ||
        config->output_bits < 32 || config->output_bits > 48 ||
        !config->leaf_budget ||
        yudi_gmu_platform_hfi_iova(config->hfi_iova) != YUDI_GMU_PLATFORM_OK)
        return YUDI_GMU_MEMORY_INVALID;

    int status = add_firmware_blocks(plan, firmware, firmware_bytes);
    if (status != YUDI_GMU_MEMORY_OK) {
        zero_bytes(plan, sizeof(*plan));
        return status;
    }
    if (insert_block(plan, config->hfi_iova, YUDI_HFI_MEM_BYTES,
                     YUDI_GMU_MEMORY_HFI, 1) < 0) {
        zero_bytes(plan, sizeof(*plan));
        return YUDI_GMU_MEMORY_LAYOUT;
    }
    if (config->log_iova &&
        insert_block(plan, config->log_iova, YUDI_GMU_MEMORY_LOG_BYTES,
                     YUDI_GMU_MEMORY_LOG, 1) < 0) {
        zero_bytes(plan, sizeof(*plan));
        return YUDI_GMU_MEMORY_LAYOUT;
    }

    /* A page-rounded backing span must not cover the table pool. */
    {
        uint64_t backing_end = config->backing_base;
        for (size_t i = 0; i < plan->block_count; ++i)
            backing_end += plan->blocks[i].mapped_bytes;
        const uint64_t pool_bytes =
            (uint64_t)table_capacity_pages * YUDI_GMU_MEMORY_PAGE;
        if (config->table_physical < backing_end &&
            (uint64_t)config->backing_base < config->table_physical + pool_bytes) {
            zero_bytes(plan, sizeof(*plan));
            return YUDI_GMU_MEMORY_LAYOUT;
        }
    }

    status = assign_physical(plan, config);
    if (status != YUDI_GMU_MEMORY_OK) {
        zero_bytes(plan, sizeof(*plan));
        return status;
    }
    if (plan->leaf_pages > config->leaf_budget) {
        zero_bytes(plan, sizeof(*plan));
        return YUDI_GMU_MEMORY_CAPACITY;
    }

    ArmSmmu4KRange ranges[YUDI_GMU_MEMORY_MAX_BLOCKS];
    for (size_t i = 0; i < plan->block_count; ++i) {
        const YudiGmuMemoryBlock *block = &plan->blocks[i];
        ranges[i].iova = block->iova;
        ranges[i].physical = block->physical;
        ranges[i].bytes = block->mapped_bytes;
        ranges[i].permissions = ArmSmmu4KRead | ArmSmmu4KWrite |
                                ArmSmmu4KPrivileged;
        if (block->region == YUDI_GMU_REGION_CACHE)
            ranges[i].permissions |= ArmSmmu4KExecute;
        ranges[i].writeback = 0;
        ranges[i].shareability = 2;
    }
    ArmSmmu4KConfig table_config;
    ArmSmmu4KResult result;
    zero_bytes(&table_config, sizeof(table_config));
    zero_bytes(&result, sizeof(result));
    table_config.input_bits = config->input_bits;
    table_config.output_bits = config->output_bits;
    table_config.table_physical = config->table_physical;
    table_config.leaf_budget = config->leaf_budget;
    const ArmSmmu4KStatus built = ArmSmmu4KBuild(
        &table_config, ranges, plan->block_count, tables,
        table_capacity_pages, &result);
    if (built != ArmSmmu4KSuccess) {
        zero_bytes(plan, sizeof(*plan));
        return (built == ArmSmmu4KCapacity || built == ArmSmmu4KBudget)
                   ? YUDI_GMU_MEMORY_CAPACITY
                   : ((built == ArmSmmu4KArgument)
                          ? YUDI_GMU_MEMORY_INVALID
                          : YUDI_GMU_MEMORY_LAYOUT);
    }
    if (result.table_pages > table_capacity_pages ||
        result.leaf_pages != plan->leaf_pages ||
        result.root_physical != config->table_physical) {
        zero_bytes(plan, sizeof(*plan));
        return YUDI_GMU_MEMORY_CAPACITY;
    }
    plan->table_pages = result.table_pages;
    plan->root_physical = result.root_physical;
    return YUDI_GMU_MEMORY_OK;
}

int yudi_gmu_memory_audit_declared(
    const YudiGmuMemoryConfig *config, const YudiGmuMemoryPlan *plan,
    const ArmSmmu4KTableIo *io, size_t table_capacity_pages,
    size_t read_budget, YudiGmuMemoryAuditPlan *audit,
    ArmSmmu4KAuditResult *result)
{
    if (!config || !plan || !io || !io->read_descriptor || !audit || !result ||
        !plan->block_count || plan->block_count > YUDI_GMU_MEMORY_MAX_BLOCKS ||
        !table_capacity_pages || table_capacity_pages > sizeof(audit->visited) ||
        plan->table_pages > table_capacity_pages || !read_budget)
        return YUDI_GMU_MEMORY_INVALID;
    zero_bytes(audit, sizeof(*audit));

    audit->config.input_bits = config->input_bits;
    audit->config.output_bits = config->output_bits;
    audit->config.table_physical = config->table_physical;
    audit->config.leaf_budget = config->leaf_budget;
    audit->result.root_physical = plan->root_physical;
    audit->result.mair = 0xff44;
    audit->result.table_pages = plan->table_pages;
    audit->result.leaf_pages = plan->leaf_pages;
    audit->result.start_level = 4 - (config->input_bits - 12 + 8) / 9;
    audit->result.upper_region = 0;
    for (size_t i = 0; i < plan->block_count; ++i) {
        const YudiGmuMemoryBlock *block = &plan->blocks[i];
        ArmSmmu4KRange *range = &audit->ranges[i];
        range->iova = block->iova;
        range->physical = block->physical;
        range->bytes = block->mapped_bytes;
        range->permissions = ArmSmmu4KRead | ArmSmmu4KWrite |
                             ArmSmmu4KPrivileged;
        if (block->region == YUDI_GMU_REGION_CACHE)
            range->permissions |= ArmSmmu4KExecute;
        range->writeback = 0;
        range->shareability = 2;
    }
    audit->region.ranges = audit->ranges;
    audit->region.range_count = plan->block_count;
    audit->region.capacity_pages = table_capacity_pages;
    audit->region.read_budget = read_budget;
    audit->region.visited = audit->visited;
    audit->region.visited_bytes = sizeof(audit->visited);

    ArmSmmu4KContextConfig context;
    zero_bytes(&context, sizeof(context));
    context.lower = &audit->config;
    context.lower_tables = &audit->result;
    ArmSmmu4KAuditConfig table_io;
    zero_bytes(&table_io, sizeof(table_io));
    table_io.io = *io;
    table_io.lower = &audit->region;

    const ArmSmmu4KStatus status =
        ArmSmmu4KAuditDeclaredContext(&context, &table_io, result);
    return status == ArmSmmu4KSuccess ? YUDI_GMU_MEMORY_OK
                                      : YUDI_GMU_MEMORY_LAYOUT;
}
