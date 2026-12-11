/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the stage22 firmware payload platform backend. */
#include "yudi_gmu_load.h"
#include "yudi_hfi.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yudi_gmu_memory.h"

#define TABLE_PAGES 32u
#define MEMORY_BYTES (96u * 4096u)
#define MEMORY_PHYSICAL UINT64_C(0x84d450000)

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint64_t g_tables[TABLE_PAGES * 512] __attribute__((aligned(4096)));
static uint8_t g_memory[MEMORY_BYTES] __attribute__((aligned(4096)));

#define GMU_WORDS (YUDI_GMU_LOAD_GMU_BYTES / 4u)

typedef struct {
    uint32_t words[GMU_WORDS];
    unsigned writes;
    unsigned reads;
    unsigned cleans;
    int fail_write_reg;
    int corrupt_read_reg;
    int fail_clean;
} Fake;

static uint32_t fake_index(uint32_t reg)
{
    uint32_t offset = 0;
    CHECK(yudi_gmu_load_tcm_offset(reg, &offset) == 0);
    CHECK((offset & 3u) == 0 && offset / 4u < GMU_WORDS);
    return offset / 4u;
}

static int fake_read(void *cookie, unsigned window, uint32_t reg,
                     uint32_t *value)
{
    Fake *f = cookie;
    CHECK(window == YUDI_GMU_WINDOW_GMU && value);
    const uint32_t index = fake_index(reg);
    ++f->reads;
    *value = f->words[index];
    if ((int)reg == f->corrupt_read_reg) *value ^= 1u;
    return 0;
}

static int fake_write(void *cookie, unsigned window, uint32_t reg,
                      uint32_t value)
{
    Fake *f = cookie;
    CHECK(window == YUDI_GMU_WINDOW_GMU);
    if ((int)reg == f->fail_write_reg) return -7;
    f->words[fake_index(reg)] = value;
    ++f->writes;
    return 0;
}

static int fake_barrier(void *cookie) { (void)cookie; return 0; }
static void fake_wait(void *cookie, unsigned us) { (void)cookie; (void)us; }

static int fake_clean(void *cookie, void *address, size_t bytes)
{
    Fake *f = cookie;
    CHECK(address && bytes);
    CHECK((uint8_t *)address >= g_memory);
    CHECK((uint8_t *)address + bytes <= g_memory + sizeof(g_memory));
    ++f->cleans;
    return f->fail_clean ? -9 : 0;
}

static YudiGmuMemoryConfig config(void)
{
    YudiGmuMemoryConfig c;
    memset(&c, 0, sizeof(c));
    c.backing_base = MEMORY_PHYSICAL + TABLE_PAGES * 4096u;
    c.backing_limit = MEMORY_PHYSICAL + MEMORY_BYTES;
    c.table_physical = MEMORY_PHYSICAL;
    c.hfi_iova = 0x60100000u;
    c.log_iova = 0x60104000u;
    c.input_bits = 32;
    c.output_bits = 36;
    c.leaf_budget = 128;
    return c;
}

static uint8_t *read_firmware(const char *path, size_t *bytes)
{
    FILE *file = fopen(path, "rb");
    long size;
    uint8_t *data;
    CHECK(file);
    CHECK(!fseek(file, 0, SEEK_END));
    size = ftell(file);
    CHECK(size == 57272);
    rewind(file);
    data = malloc((size_t)size);
    CHECK(data);
    CHECK(fread(data, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    *bytes = (size_t)size;
    return data;
}

static const uint8_t *payload(const uint8_t *firmware, size_t bytes,
                              uint32_t address, uint32_t length)
{
    size_t at = 0;
    while (at + 16 <= bytes) {
        uint32_t block_address, block_length;
        memcpy(&block_address, firmware + at, 4);
        memcpy(&block_length, firmware + at + 4, 4);
        if (block_address == address && block_length == length)
            return firmware + at + 16;
        at += 16 + block_length;
    }
    return NULL;
}

static void setup(YudiGmuLoadIo *load, YudiGmuOps *ops, Fake *fake,
                  const YudiGmuMemoryPlan *plan)
{
    memset(fake, 0, sizeof(*fake));
    fake->fail_write_reg = -1;
    fake->corrupt_read_reg = -1;
    memset(g_memory, 0xa5, sizeof(g_memory));
    memset(load, 0, sizeof(*load));
    load->plan = plan;
    load->mapping = g_memory;
    load->physical = MEMORY_PHYSICAL;
    load->bytes = sizeof(g_memory);
    load->cookie = fake;
    load->clean_cookie = fake;
    load->read32 = fake_read;
    load->write32 = fake_write;
    load->clean = fake_clean;
    load->verify_tcm = 1;

    memset(ops, 0, sizeof(*ops));
    ops->cookie = fake;
    ops->read32 = fake_read;
    ops->write32 = fake_write;
    ops->barrier = fake_barrier;
    ops->wait_us = fake_wait;
    ops->prealloc_block = yudi_gmu_load_prealloc;
    ops->load_block = yudi_gmu_load_block;
}

static void test_real_payloads(const uint8_t *firmware, size_t bytes)
{
    YudiGmuMemoryConfig cfg = config();
    YudiGmuMemoryPlan plan;
    YudiGmuLoadIo load;
    YudiGmuOps ops;
    YudiGmuDevice device;
    YudiGmuResult result;
    Fake fake;

    CHECK(yudi_gmu_memory_plan(firmware, bytes, &cfg, g_tables, TABLE_PAGES,
                               &plan) == YUDI_GMU_MEMORY_OK);
    setup(&load, &ops, &fake, &plan);
    ops.cookie = &load;
    yudi_gmu_init(&device);
    memset(&result, 0, sizeof(result));
    CHECK(yudi_gmu_load_firmware(&device, &ops, firmware, bytes, &result) ==
          YUDI_GMU_OK);
    CHECK(!device.poisoned && !device.prepared && !device.fw_ready);
    CHECK(result.prealloc_requests == 6 && result.prealloc_ignored == 5);
    CHECK(result.loaded_blocks == 4 && result.loaded_bytes == 57032);
    CHECK(load.prealloc_calls == 6 && load.dram_blocks == 1);
    CHECK(load.tcm_blocks == 3 && load.tcm_writes == 135);
    CHECK(load.tcm_readbacks == 135 && fake.writes == 135);
    CHECK(fake.reads == 135 && fake.cleans == 1);
    CHECK(load.dram_bytes == 0xdcac && load.tcm_bytes == 0x21c);
    CHECK(load.last_failure == 0);

    static const struct {
        uint32_t address, length, reg;
    } tcm[] = {
        {0x00000000, 0x1dc, YUDI_GMU_LOAD_ITCM_START},
        {0x10007f98, 0x028,
         YUDI_GMU_LOAD_DTCM_START + 0x3f98 / 4},
        {0x10007fdc, 0x018,
         YUDI_GMU_LOAD_DTCM_START + 0x3fdc / 4},
    };
    for (size_t i = 0; i < sizeof(tcm) / sizeof(tcm[0]); ++i) {
        const uint8_t *source = payload(firmware, bytes, tcm[i].address,
                                        tcm[i].length);
        CHECK(source);
        for (uint32_t j = 0; j < tcm[i].length / 4; ++j) {
            uint32_t expected;
            memcpy(&expected, source + j * 4, 4);
            CHECK(fake.words[fake_index(tcm[i].reg + j)] == expected);
        }
    }

    const YudiGmuMemoryBlock *cache = NULL;
    for (size_t i = 0; i < plan.block_count; ++i)
        if (plan.blocks[i].region == YUDI_GMU_REGION_CACHE &&
            plan.blocks[i].iova == 0x4000)
            cache = &plan.blocks[i];
    CHECK(cache);
    const uint8_t *source = payload(firmware, bytes, 0x4000, 0xdcac);
    CHECK(source);
    CHECK(cache->physical >= MEMORY_PHYSICAL &&
          cache->physical - MEMORY_PHYSICAL < sizeof(g_memory));
    const uint8_t *destination =
        g_memory + (cache->physical - MEMORY_PHYSICAL);
    CHECK(!memcmp(source, destination, 0xdcac));
    for (unsigned reg = 0; reg < GMU_WORDS; ++reg) {
        const uint32_t stock_reg = reg + YUDI_GMU_LOAD_GMU_DWORD_BIAS;
        if (!yudi_gmu_load_tcm_register(stock_reg))
            CHECK(fake.words[reg] == 0);
    }
}

static void test_prealloc_mismatch(const uint8_t *firmware, size_t bytes)
{
    YudiGmuMemoryConfig cfg = config();
    YudiGmuMemoryPlan plan;
    YudiGmuLoadIo load;
    YudiGmuOps ops;
    YudiGmuDevice device;
    YudiGmuResult result;
    Fake fake;

    CHECK(yudi_gmu_memory_plan(firmware, bytes, &cfg, g_tables, TABLE_PAGES,
                               &plan) == YUDI_GMU_MEMORY_OK);
    plan.blocks[0].bytes -= 1;
    setup(&load, &ops, &fake, &plan);
    ops.cookie = &load;
    yudi_gmu_init(&device);
    CHECK(yudi_gmu_load_firmware(&device, &ops, firmware, bytes, &result) ==
          YUDI_GMU_IO);
    CHECK(device.poisoned && load.prealloc_calls == 0);
    CHECK(fake.writes == 0 && load.tcm_writes == 0 && load.dram_blocks == 0);
    CHECK(load.last_failure == YUDI_GMU_LOAD_MAPPING);
}

static void test_payload_bounds(void)
{
    YudiGmuMemoryPlan plan;
    YudiGmuLoadIo load;
    YudiGmuOps ops;
    Fake fake;
    uint8_t data[32] = {0};

    memset(&plan, 0, sizeof(plan));
    plan.block_count = 1;
    plan.blocks[0].iova = 0x4000;
    plan.blocks[0].bytes = 0xdcac;
    plan.blocks[0].mapped_bytes = 0xe000;
    plan.blocks[0].physical = MEMORY_PHYSICAL + 0x20000;
    plan.blocks[0].region = YUDI_GMU_REGION_CACHE;
    setup(&load, &ops, &fake, &plan);

    CHECK(yudi_gmu_load_block(&load, YUDI_GMU_REGION_CACHE, 0x4000,
                              data, 16) == YUDI_GMU_LOAD_OK);
    CHECK(load.dram_blocks == 1 && fake.cleans == 1);
    CHECK(yudi_gmu_load_block(&load, YUDI_GMU_REGION_CACHE,
                              0x4000 + 0xdcac - 8, data, 16) ==
          YUDI_GMU_LOAD_MAPPING);
    CHECK(yudi_gmu_load_block(&load, YUDI_GMU_REGION_ITCM, 0x3ffc,
                              data, 8) == YUDI_GMU_LOAD_BOUNDS);
    CHECK(yudi_gmu_load_block(&load, YUDI_GMU_REGION_DTCM, 0x10007ffc,
                              data, 8) == YUDI_GMU_LOAD_BOUNDS);
    CHECK(yudi_gmu_load_block(&load, YUDI_GMU_REGION_ITCM, 0,
                              data, 6) == YUDI_GMU_LOAD_ARGUMENT);
    CHECK(yudi_gmu_load_block(&load, YUDI_GMU_REGION_CACHE, 0x4000,
                              data, 0) == YUDI_GMU_LOAD_ARGUMENT);
    CHECK(yudi_gmu_load_block(NULL, YUDI_GMU_REGION_CACHE, 0x4000,
                              data, 16) == YUDI_GMU_LOAD_ARGUMENT);
}

static void test_tcm_write_and_readback_failures(const uint8_t *firmware,
                                                 size_t bytes)
{
    YudiGmuMemoryConfig cfg = config();
    YudiGmuMemoryPlan plan;
    YudiGmuLoadIo load;
    YudiGmuOps ops;
    YudiGmuDevice device;
    YudiGmuResult result;
    Fake fake;

    CHECK(yudi_gmu_memory_plan(firmware, bytes, &cfg, g_tables, TABLE_PAGES,
                               &plan) == YUDI_GMU_MEMORY_OK);
    setup(&load, &ops, &fake, &plan);
    ops.cookie = &load;
    fake.fail_write_reg = YUDI_GMU_LOAD_ITCM_START + 4;
    yudi_gmu_init(&device);
    CHECK(yudi_gmu_load_firmware(&device, &ops, firmware, bytes, &result) ==
          YUDI_GMU_IO);
    CHECK(device.poisoned && fake.writes == 4);
    CHECK(load.tcm_writes == 4 && load.last_failure == YUDI_GMU_LOAD_MMIO);
    CHECK(yudi_gmu_load_firmware(&device, &ops, firmware, bytes, &result) ==
          YUDI_GMU_POISONED);
    CHECK(fake.writes == 4);

    setup(&load, &ops, &fake, &plan);
    ops.cookie = &load;
    fake.corrupt_read_reg = YUDI_GMU_LOAD_ITCM_START + 3;
    yudi_gmu_init(&device);
    CHECK(yudi_gmu_load_firmware(&device, &ops, firmware, bytes, &result) ==
          YUDI_GMU_IO);
    CHECK(device.poisoned && load.tcm_writes == 4);
    CHECK(load.tcm_readbacks == 4);
    CHECK(load.last_failure == YUDI_GMU_LOAD_VERIFY);
    CHECK(fake.writes == 4);

    setup(&load, &ops, &fake, &plan);
    ops.cookie = &load;
    fake.fail_clean = 1;
    yudi_gmu_init(&device);
    CHECK(yudi_gmu_load_firmware(&device, &ops, firmware, bytes, &result) ==
          YUDI_GMU_IO);
    CHECK(device.poisoned && fake.cleans == 1);
    CHECK(load.dram_blocks == 0 && load.tcm_blocks == 1);
    CHECK(load.last_failure == YUDI_GMU_LOAD_CACHE);
}

static void test_tcm_register_whitelist(void)
{
    CHECK(yudi_gmu_load_tcm_register(0x1b400));
    CHECK(yudi_gmu_load_tcm_register(0x1bfff));
    CHECK(yudi_gmu_load_tcm_register(0x1c3ff));
    CHECK(yudi_gmu_load_tcm_register(0x1c400));
    CHECK(yudi_gmu_load_tcm_register(0x1d3ff));
    CHECK(!yudi_gmu_load_tcm_register(0x1b3ff));
    CHECK(!yudi_gmu_load_tcm_register(0x1d400));
    CHECK(!yudi_gmu_load_tcm_register(0x1000b400));
    CHECK(!yudi_gmu_load_tcm_register(0x1000c400));
    CHECK(!yudi_gmu_load_tcm_register(YUDI_GMU_CM3_SYSRESET));
    CHECK(!yudi_gmu_load_tcm_register(YUDI_GMU_CM3_FW_INIT_RESULT));
    CHECK(!yudi_gmu_load_tcm_register(YUDI_GMU_HFI_CTRL_STATUS));
    CHECK(!yudi_gmu_load_tcm_register(0));
}

static void test_tcm_gmu_translation(void)
{
    static const struct {
        uint32_t reg, offset;
    } cases[] = {
        {0x1b400, 0x5000}, {0x1b401, 0x5004},
        {0x1bfff, 0x7ffc}, {0x1c3ff, 0x8ffc},
        {0x1c400, 0x9000}, {0x1d3ff, 0xcffc},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t offset = 0;
        CHECK(yudi_gmu_load_tcm_offset(cases[i].reg, &offset) == 0);
        CHECK(offset == cases[i].offset);
    }
    uint32_t offset = 0;
    CHECK(yudi_gmu_load_tcm_offset(0x1b3ff, &offset) != 0);
    CHECK(yudi_gmu_load_tcm_offset(0x1d400, &offset) != 0);
    CHECK(yudi_gmu_load_tcm_offset(0x1000b400, &offset) != 0);
    CHECK(yudi_gmu_load_tcm_offset(0x1b400, NULL) != 0);
}

static const YudiGmuMemoryBlock *block_for(const YudiGmuMemoryPlan *plan,
                                           unsigned region)
{
    for (size_t i = 0; i < plan->block_count; ++i)
        if (plan->blocks[i].region == region) return &plan->blocks[i];
    return NULL;
}

static void test_hfi_log_backing(const uint8_t *firmware, size_t bytes)
{
    YudiGmuMemoryConfig memory_config = config();
    YudiGmuMemoryPlan plan;
    CHECK(yudi_gmu_memory_plan(firmware, bytes, &memory_config,
                               g_tables, TABLE_PAGES, &plan) == 0);
    const YudiGmuMemoryBlock *hfi = block_for(&plan, YUDI_GMU_MEMORY_HFI);
    const YudiGmuMemoryBlock *log = block_for(&plan, YUDI_GMU_MEMORY_LOG);
    CHECK(hfi && log);
    CHECK(hfi->iova == 0x60100000u && hfi->bytes == YUDI_HFI_MEM_BYTES);
    CHECK(log->iova == 0x60104000u && log->bytes == 0x4000u);

    YudiGmuLoadIo load;
    YudiGmuOps ops;
    Fake fake;
    setup(&load, &ops, &fake, &plan);
    fake.cleans = 0;
    memset(g_memory + TABLE_PAGES * 4096, 0xa5,
           sizeof(g_memory) - TABLE_PAGES * 4096);

    CHECK(yudi_gmu_load_prepare_hfi_log(&load) == 0);
    YudiHfiTable *table = (YudiHfiTable *)((uint8_t *)g_memory +
        (hfi->physical - MEMORY_PHYSICAL));
    CHECK(yudi_hfi_table_validate(table, hfi->iova) == 0);
    const uint8_t *log_bytes = (const uint8_t *)g_memory +
        (log->physical - MEMORY_PHYSICAL);
    for (size_t i = 0; i < log->bytes; ++i) CHECK(log_bytes[i] == 0);
    CHECK(fake.cleans == 2);

    CHECK(yudi_gmu_load_prepare_hfi_log(&load) == 0);
    CHECK(fake.cleans == 4);

    load.plan = NULL;
    CHECK(yudi_gmu_load_prepare_hfi_log(&load) ==
          YUDI_GMU_LOAD_ARGUMENT);
    load.plan = &plan;
    load.bytes = 0;
    CHECK(yudi_gmu_load_prepare_hfi_log(&load) ==
          YUDI_GMU_LOAD_ARGUMENT);
    load.bytes = sizeof(g_memory);
    load.read32 = NULL;
    load.write32 = NULL;
    CHECK(yudi_gmu_load_prepare_hfi_log(&load) == 0);
}

int main(int argc, char **argv)
{
    size_t bytes = 0;
    uint8_t *firmware;
    if (argc != 2) {
        fprintf(stderr, "usage: %s gmu_gen70000.bin\n", argv[0]);
        return 2;
    }
    firmware = read_firmware(argv[1], &bytes);
    test_real_payloads(firmware, bytes);
    test_prealloc_mismatch(firmware, bytes);
    test_payload_bounds();
    test_tcm_write_and_readback_failures(firmware, bytes);
    test_tcm_register_whitelist();
    test_tcm_gmu_translation();
    test_hfi_log_backing(firmware, bytes);
    free(firmware);
    puts("PASS yudi_gmu_load");
    return 0;
}
