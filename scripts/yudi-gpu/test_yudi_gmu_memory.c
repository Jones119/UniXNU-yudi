/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the offline GMU memory/SMMU stage-1 planner.  The firmware
 * path is the pinned yudi GMU image; no device or kernel image is touched. */
#include "yudi_gmu_memory.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ArmSmmu4K.h"
#include "ArmSmmu4KContext.h"
#include "yudi_gmu.h"
#include "yudi_hfi.h"

#define TABLE_PAGES 32u
#define TABLE_PHYSICAL UINT64_C(0x90000000)
#define BACKING_BASE 0x80000000u
#define BACKING_LIMIT 0x80100000u
#define HFI_IOVA 0x60100000u
#define LOG_IOVA 0x60104000u

static uint64_t g_tables[TABLE_PAGES * 512] __attribute__((aligned(4096)));

static YudiGmuMemoryConfig default_config(void)
{
    YudiGmuMemoryConfig config;
    memset(&config, 0, sizeof(config));
    config.backing_base = BACKING_BASE;
    config.backing_limit = BACKING_LIMIT;
    config.table_physical = TABLE_PHYSICAL;
    config.hfi_iova = HFI_IOVA;
    config.log_iova = LOG_IOVA;
    config.input_bits = 32;
    config.output_bits = 40;
    config.leaf_budget = 128;
    return config;
}

static uint8_t *load_firmware(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    long size;
    uint8_t *data;
    if (!file) return NULL;
    if (fseek(file, 0, SEEK_END) || (size = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET)) {
        fclose(file);
        return NULL;
    }
    data = (uint8_t *)malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *bytes = (size_t)size;
    return data;
}

static uint64_t leaf_entry(const uint64_t *tables,
                           const ArmSmmu4KResult *result, uint32_t iova,
                           uint64_t table_physical)
{
    size_t table = 0;
    for (unsigned level = result->start_level; level < 3; ++level) {
        const unsigned shift = 39 - 9 * level;
        const size_t slot = table * 512 + ((iova >> shift) & 511u);
        const uint64_t entry = tables[slot];
        assert((entry & 3u) == 3u);
        table = (size_t)(((entry & UINT64_C(0x0000fffffffff000)) -
                          table_physical) /
                         4096u);
        assert(table < TABLE_PAGES);
    }
    return tables[table * 512 + ((iova >> 12) & 511u)];
}

static void check_leaf(const uint64_t *tables, const ArmSmmu4KResult *result,
                       uint32_t iova, uint32_t physical)
{
    const uint64_t entry = leaf_entry(tables, result, iova, TABLE_PHYSICAL);
    assert((entry & UINT64_C(0x0000fffffffff000)) == physical);
    assert(entry & (1u << 10));                    /* AF */
    assert(entry & (1u << 11));                    /* nG */
    assert(((entry >> 8) & 3u) == 2u);             /* outer shareable */
    assert(((entry >> 6) & 3u) == 0u);             /* privileged RW */
    assert((entry & (1u << 2)) == 0);              /* non-cacheable */
    assert(((entry >> 53) & 3u) == 3u);            /* PXN/UXN */
}

static void test_real_firmware_plan(const uint8_t *firmware, size_t bytes)
{
    const YudiGmuMemoryConfig config = default_config();
    YudiGmuMemoryPlan plan;
    ArmSmmu4KConfig table_config = {0};
    ArmSmmu4KResult result = {0};
    ArmSmmu4KRange ranges[8];
    static const struct {
        uint32_t iova, bytes, mapped, physical, region, persistent;
    } expected[] = {
        {0x00004000u, 0x0000dcacu, 0x0000e000u, 0x80000000u,
         YUDI_GMU_REGION_CACHE, 0},
        {0x00100000u, 0x000088b0u, 0x00009000u, 0x8000e000u,
         YUDI_GMU_REGION_CACHE, 0},
        {0x00200000u, 0x00012a80u, 0x00013000u, 0x80017000u,
         YUDI_GMU_REGION_CACHE, 0},
        {0x00300000u, 0x00006e28u, 0x00007000u, 0x8002a000u,
         YUDI_GMU_REGION_CACHE, 0},
        {0x60000000u, 0x00001000u, 0x00001000u, 0x80031000u,
         YUDI_GMU_REGION_NONCACHED_KERNEL, 1},
        {0x60001000u, 0x00001000u, 0x00001000u, 0x80032000u,
         YUDI_GMU_REGION_NONCACHED_KERNEL, 1},
        {HFI_IOVA, YUDI_HFI_MEM_BYTES, 0x00004000u, 0x80033000u,
         YUDI_GMU_MEMORY_HFI, 1},
        {LOG_IOVA, 0x00004000u, 0x00004000u, 0x80037000u,
         YUDI_GMU_MEMORY_LOG, 1},
    };

    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables,
                                TABLE_PAGES, &plan) == YUDI_GMU_MEMORY_OK);
    assert(plan.block_count == sizeof(expected) / sizeof(expected[0]));
    for (size_t i = 0; i < plan.block_count; ++i) {
        assert(plan.blocks[i].iova == expected[i].iova);
        assert(plan.blocks[i].bytes == expected[i].bytes);
        assert(plan.blocks[i].mapped_bytes == expected[i].mapped);
        assert(plan.blocks[i].physical == expected[i].physical);
        assert(plan.blocks[i].region == expected[i].region);
        assert(plan.blocks[i].persistent == expected[i].persistent);
    }
    assert(plan.leaf_pages == 59);
    assert(plan.table_pages == 6);
    assert(plan.root_physical == TABLE_PHYSICAL);
    assert(plan.backing_end == 0x8003b000u);

    /* Independently rebuild the same ranges to prove the published counts and
     * that every first and last leaf carries the assigned physical page. */
    for (size_t i = 0; i < plan.block_count; ++i) {
        ranges[i].iova = plan.blocks[i].iova;
        ranges[i].physical = plan.blocks[i].physical;
        ranges[i].bytes = plan.blocks[i].mapped_bytes;
        ranges[i].permissions = ArmSmmu4KRead | ArmSmmu4KWrite |
                                ArmSmmu4KPrivileged;
        if (plan.blocks[i].region == YUDI_GMU_REGION_CACHE)
            ranges[i].permissions |= ArmSmmu4KExecute;
        ranges[i].writeback = 0;
        ranges[i].shareability = 2;
    }
    table_config.input_bits = config.input_bits;
    table_config.output_bits = config.output_bits;
    table_config.table_physical = config.table_physical;
    table_config.leaf_budget = config.leaf_budget;
    memset(g_tables, 0, sizeof(g_tables));
    assert(ArmSmmu4KBuild(&table_config, ranges, plan.block_count, g_tables,
                          TABLE_PAGES, &result) == ArmSmmu4KSuccess);
    assert(result.leaf_pages == plan.leaf_pages);
    assert(result.table_pages == plan.table_pages);
    for (size_t i = 0; i < plan.block_count; ++i) {
        const uint32_t last = plan.blocks[i].iova +
                              plan.blocks[i].mapped_bytes - 4096u;
        check_leaf(g_tables, &result, plan.blocks[i].iova,
                   plan.blocks[i].physical);
        check_leaf(g_tables, &result, last,
                   plan.blocks[i].physical +
                       plan.blocks[i].mapped_bytes - 4096u);
    }
}

static void test_metadata_only_firmware(const uint8_t *firmware, size_t bytes)
{
    uint8_t metadata[0xb0];
    const YudiGmuMemoryConfig config = default_config();
    YudiGmuMemoryPlan plan;

    assert(bytes >= sizeof(metadata));
    memcpy(metadata, firmware, sizeof(metadata));
    assert(yudi_gmu_memory_plan(metadata, sizeof(metadata), &config, g_tables,
                                TABLE_PAGES, &plan) == YUDI_GMU_MEMORY_OK);
    assert(plan.block_count == 8);
    assert(plan.leaf_pages == 59);
    assert(plan.blocks[6].region == YUDI_GMU_MEMORY_HFI);
    assert(plan.blocks[7].region == YUDI_GMU_MEMORY_LOG);
}

static uint8_t *find_block(uint8_t *firmware, size_t bytes, uint32_t address,
                           uint32_t length)
{
    size_t offset = 0;
    while (offset + 16 <= bytes) {
        uint32_t block_address, block_length;
        memcpy(&block_address, firmware + offset, 4);
        memcpy(&block_length, firmware + offset + 4, 4);
        if (block_address == address && block_length == length)
            return firmware + offset;
        offset += 16 + block_length;
    }
    return NULL;
}

static void test_rejections(const uint8_t *firmware, size_t bytes)
{
    const YudiGmuMemoryConfig config = default_config();
    YudiGmuMemoryConfig bad;
    YudiGmuMemoryPlan plan;

    assert(yudi_gmu_memory_plan(NULL, bytes, &config, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    assert(yudi_gmu_memory_plan(firmware, 0, &config, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    assert(yudi_gmu_memory_plan(firmware, bytes, NULL, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    assert(yudi_gmu_memory_plan(firmware, bytes, &config, NULL, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables, 0,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables,
                                TABLE_PAGES, NULL) == YUDI_GMU_MEMORY_INVALID);

    bad = config;
    bad.backing_base = 0x80000800u;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.backing_limit = bad.backing_base;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.table_physical++;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.hfi_iova = 0x60100800u;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.hfi_iova = 0;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.log_iova = 0x60104800u;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.input_bits = 31;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.output_bits = 49;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.leaf_budget = 0;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_INVALID);
    bad = config;
    bad.leaf_budget = 58;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_CAPACITY);
    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables, 5,
                                &plan) == YUDI_GMU_MEMORY_CAPACITY);
    assert(plan.block_count == 0 && plan.table_pages == 0);

    bad = config;
    bad.backing_base = 0xffffe000u;
    bad.backing_limit = 0xfffff000u;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_LAYOUT);
    bad = config;
    bad.hfi_iova = 0x60000000u; /* overlaps the persistent firmware block */
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_LAYOUT);
    bad = config;
    bad.log_iova = HFI_IOVA;
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_LAYOUT);
    bad = config;
    bad.table_physical = 0x80010000u; /* inside the backing span */
    assert(yudi_gmu_memory_plan(firmware, bytes, &bad, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_LAYOUT);

    assert(yudi_gmu_memory_plan(firmware, bytes - 1, &config, g_tables,
                                TABLE_PAGES, &plan) == YUDI_GMU_MEMORY_FIRMWARE);
}

static void test_context_image(void)
{
    ArmSmmu4KConfig config;
    ArmSmmu4KRange range;
    ArmSmmu4KResult result;
    ArmSmmu4KContextConfig context;
    ArmSmmu4KContextImage image;

    memset(&config, 0, sizeof(config));
    config.input_bits = 32;
    config.output_bits = 40;
    config.table_physical = TABLE_PHYSICAL;
    config.leaf_budget = 4;
    range.iova = 0x4000u;
    range.physical = 0x80000000u;
    range.bytes = 0x1000u;
    range.permissions = ArmSmmu4KRead | ArmSmmu4KWrite |
                        ArmSmmu4KPrivileged;
    range.writeback = 0;
    range.shareability = 2;
    memset(g_tables, 0, sizeof(g_tables));
    assert(ArmSmmu4KBuild(&config, &range, 1, g_tables, TABLE_PAGES,
                          &result) == ArmSmmu4KSuccess);

    /* ID0/ID2 are synthetic here: bank and ASID are caller inputs, never
     * inferred from yudi FDT. The image proves the coherent-walk no-stall
     * context that the platform must program once it owns the bank. */
    memset(&context, 0, sizeof(context));
    context.lower = &config;
    context.lower_tables = &result;
    context.id0 = 1u << 30;                 /* S1TS */
    context.id2 = (1u << 12) | (2u << 4);   /* 4K PTFS, 40-bit OAS, 32-bit IAS */
    context.asid = 7;
    context.coherent_walk = 1;
    context.stall_on_fault = 0;
    context.continue_after_fault = 1;
    assert(ArmSmmu4KEncodeContext(&context, &image) == ArmSmmu4KSuccess);
    assert(image.cbar == 0x1f300u);
    assert(image.cba2r == 1u);
    assert(image.tcr == ((2u << 30) | (1u << 23) | 0x3500u | (64u - 32u)));
    assert(image.tcr2 == ((7u << 15) | (1u << 4) | 2u));
    assert(image.ttbr0 == ((UINT64_C(7) << 48) | TABLE_PHYSICAL));
    assert(image.ttbr1 == (UINT64_C(7) << 48));
    assert(image.mair0 == 0xff44u && image.mair1 == 0);
    assert(image.sctlr == (0x1067u | (1u << 8)));
    assert(image.reserved_zero == 0);
}

static uint64_t descriptor_reads;
static int corrupt_descriptor;

static int read_descriptor(void *cookie, uint64_t physical, uint64_t *value)
{
    uint64_t base = *(uint64_t *)cookie;
    if (physical < base || physical - base >= TABLE_PAGES * 4096 ||
        (physical & 7u) || !value)
        return -1;
    ++descriptor_reads;
    *value = g_tables[(physical - base) / 8u];
    if (corrupt_descriptor && physical == base + 4096u)
        *value ^= UINT64_C(1) << 2;
    return 0;
}

static void test_declared_audit(const uint8_t *firmware, size_t bytes)
{
    YudiGmuMemoryConfig config = default_config();
    YudiGmuMemoryPlan plan;
    YudiGmuMemoryAuditPlan audit;
    ArmSmmu4KAuditResult result;
    ArmSmmu4KTableIo io = {&config.table_physical, read_descriptor};

    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables,
                                TABLE_PAGES, &plan) == YUDI_GMU_MEMORY_OK);
    descriptor_reads = 0;
    corrupt_descriptor = 0;
    assert(yudi_gmu_memory_audit_declared(&config, &plan, &io, TABLE_PAGES,
                                           20000, &audit, &result) ==
           YUDI_GMU_MEMORY_OK);
    assert(result.complete == 1 && result.lower.complete == 1);
    assert(result.lower.table_pages == plan.table_pages);
    assert(result.lower.leaf_pages == plan.leaf_pages);
    assert(result.lower.descriptor_reads >= plan.table_pages * 512u);

    corrupt_descriptor = 1;
    assert(yudi_gmu_memory_audit_declared(&config, &plan, &io, TABLE_PAGES,
                                          20000, &audit, &result) !=
           YUDI_GMU_MEMORY_OK);
    corrupt_descriptor = 0;
    assert(yudi_gmu_memory_audit_declared(&config, &plan, &io, TABLE_PAGES,
                                          10, &audit, &result) !=
           YUDI_GMU_MEMORY_OK);
    assert(yudi_gmu_memory_audit_declared(&config, &plan, NULL, TABLE_PAGES,
                                          20000, &audit, &result) ==
           YUDI_GMU_MEMORY_INVALID);
}

static void test_high_physical_address(const uint8_t *firmware, size_t bytes)
{
    YudiGmuMemoryConfig config = default_config();
    YudiGmuMemoryPlan plan;
    config.output_bits = 36;
    config.backing_base = UINT64_C(0x100000000);
    config.backing_limit = config.backing_base + 0x100000u;
    config.table_physical = config.backing_base + 0x100000u;
    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables,
                                TABLE_PAGES, &plan) == YUDI_GMU_MEMORY_OK);
    assert(plan.blocks[0].physical == UINT64_C(0x100000000));
    assert(plan.backing_end > UINT32_MAX);
    for (size_t i = 0; i < plan.block_count; ++i)
        assert(plan.blocks[i].physical >= UINT64_C(0x100000000));

    config.backing_limit = config.backing_base + 0x1000u;
    assert(yudi_gmu_memory_plan(firmware, bytes, &config, g_tables,
                                TABLE_PAGES, &plan) ==
           YUDI_GMU_MEMORY_LAYOUT);
}

static void test_payload_outside_prealloc(const uint8_t *firmware, size_t bytes)
{
    uint8_t *copy = (uint8_t *)malloc(bytes);
    const YudiGmuMemoryConfig config = default_config();
    YudiGmuMemoryPlan plan;
    uint8_t *block;

    assert(copy != NULL);
    memcpy(copy, firmware, bytes);
    block = find_block(copy, bytes, 0x4000u, 0xdcacu);
    assert(block != NULL);
    /* Keep the payload in GMU_CACHE but move it past the 0x4000/0xdcac
     * reservation; the stock find_gmu_memdesc containment must reject it. */
    block[0] = 0x00;
    block[1] = 0x20;
    block[2] = 0x01;
    block[3] = 0x00;
    assert(yudi_gmu_memory_plan(copy, bytes, &config, g_tables, TABLE_PAGES,
                                &plan) == YUDI_GMU_MEMORY_FIRMWARE);
    free(copy);
}

int main(int argc, char **argv)
{
    size_t bytes = 0;
    uint8_t *firmware;

    if (argc != 2) {
        fprintf(stderr, "usage: %s <gmu_gen70000.bin>\n", argv[0]);
        return 2;
    }
    firmware = load_firmware(argv[1], &bytes);
    if (!firmware) {
        fprintf(stderr, "unable to read %s\n", argv[1]);
        return 2;
    }
    test_real_firmware_plan(firmware, bytes);
    test_metadata_only_firmware(firmware, bytes);
    test_rejections(firmware, bytes);
    test_context_image();
    test_declared_audit(firmware, bytes);
    test_high_physical_address(firmware, bytes);
    test_payload_outside_prealloc(firmware, bytes);
    free(firmware);
    puts("PASS: yudi GMU memory/SMMU dry-run plan");
    return 0;
}
