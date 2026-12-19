/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the stage 8 multi-stream SMMU contract. Fake register/table
 * backend only; no device, no real page tables, no boot. */
#include "yudi_smmu_streams.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

#define FAKE_REGS 64u

typedef struct {
    uint32_t off[FAKE_REGS];
    uint32_t val[FAKE_REGS];
    uint32_t count;
    uint32_t writes;
    int fail_write_at;
    int fail_read;
    uint32_t corrupt_offset;
    uint32_t corrupt_xor;
    uint64_t tables[4];
    uint32_t table_count;
    int fail_alloc_at;
    int fail_free;
    uint32_t tlb_calls;
    /* Write-one-to-clear register (CB FSR): the write is dropped, so a clean
     * readback models the hardware self-clear instead of a sticky value. */
    uint32_t w1c_offset;
} Fake;

static void fake_store(Fake *fake, uint32_t off, uint32_t val)
{
    for (uint32_t i = 0; i < fake->count; ++i) {
        if (fake->off[i] == off) {
            fake->val[i] = val;
            return;
        }
    }
    if (fake->count < FAKE_REGS) {
        fake->off[fake->count] = off;
        fake->val[fake->count] = val;
        ++fake->count;
    }
}

static int fake_read(void *cookie, uint32_t off, uint32_t *value)
{
    Fake *fake = (Fake *)cookie;

    if (fake->fail_read) return -1;
    for (uint32_t i = 0; i < fake->count; ++i) {
        if (fake->off[i] == off) {
            *value = fake->val[i];
            if (off == fake->corrupt_offset) *value ^= fake->corrupt_xor;
            return 0;
        }
    }
    *value = 0;
    return 0;
}

static int fake_write(void *cookie, uint32_t off, uint32_t value)
{
    Fake *fake = (Fake *)cookie;

    ++fake->writes;
    if (fake->fail_write_at && (int)fake->writes >= fake->fail_write_at)
        return -1;
    if (off == fake->w1c_offset) {
        fake_store(fake, off, 0u);
        return 0;
    }
    fake_store(fake, off, value);
    return 0;
}

static int fake_alloc(void *cookie, uint32_t level, uint64_t *phys)
{
    Fake *fake = (Fake *)cookie;

    if (fake->table_count >= 4u) return -1;
    if (fake->fail_alloc_at &&
        (int)fake->table_count + 1 >= fake->fail_alloc_at)
        return -1;
    fake->tables[fake->table_count] =
        UINT64_C(0x80000000) + (uint64_t)level * UINT64_C(0x1000);
    *phys = fake->tables[fake->table_count];
    ++fake->table_count;
    return 0;
}

static int fake_free(void *cookie, uint32_t level, uint64_t phys)
{
    Fake *fake = (Fake *)cookie;

    (void)level;
    (void)phys;
    if (fake->fail_free) return -1;
    if (fake->table_count) --fake->table_count;
    return 0;
}

static int fake_tlb(void *cookie, uint32_t asid)
{
    Fake *fake = (Fake *)cookie;

    (void)asid;
    ++fake->tlb_calls;
    return 0;
}

static void fake_io(YudiSmmuStreamIo *io, Fake *fake)
{
    memset(io, 0, sizeof(*io));
    io->cookie = fake;
    io->read32 = fake_read;
    io->write32 = fake_write;
    io->alloc_table = fake_alloc;
    io->free_table = fake_free;
    io->tlb_invalidate = fake_tlb;
}

static YudiSmmuStreamConfig make_config(void)
{
    YudiSmmuStreamConfig config;

    memset(&config, 0, sizeof(config));
    config.smr_count = 24u;
    config.cb_count = 21u;
    /* 11 SID bits: the fixture masks bit 10 (0x400), which must stay in range. */
    config.sid_bits = 11u;
    config.ssid_bits = 0u;
    config.cb_base = 0x1f000u;
    config.page_shift = 12u;
    config.bank = 2u;
    config.asid = 5u;
    config.actlr = 0x32bu;
    config.tcr = 0x80803500u;
    config.tcr2 = 6u;
    config.mair0 = 0x004400ffu;
    config.mair1 = 0u;
    config.ttbr0 = UINT64_C(0x80000000);
    config.ttbr1 = 0u;
    config.cbar = 0x0001f300u;
    config.cba2r = 5u;
    config.stream_count = 4u;
    config.streams[0].sid = 0u;
    config.streams[0].mask = 0x400u;
    config.streams[0].slot = 0u;
    config.streams[1].sid = 1u;
    config.streams[1].mask = 0x400u;
    config.streams[1].slot = 1u;
    config.streams[2].sid = 2u;
    config.streams[2].mask = 0x400u;
    config.streams[2].slot = 2u;
    config.streams[3].sid = 5u;
    config.streams[3].mask = 0x400u;
    config.streams[3].slot = 3u;
    return config;
}

static int test_plan(void)
{
    YudiSmmuStreamConfig config = make_config();
    YudiSmmuStreamPlan plan;
    YudiSmmuStreamConfig bad;

    CHECK(yudi_smmu_stream_plan(&config, &plan) == YUDI_SMMU_OK);
    CHECK(plan.route_count == 4u);
    CHECK(plan.bank == 2u && plan.asid == 5u);
    CHECK(plan.cb_page == 0x21000u && plan.gr1_page == 0x1000u);
    CHECK(plan.tables == 4u && plan.writes == 14u);
    CHECK(plan.routes[0].smr == 0x04000000u);
    CHECK(plan.routes[3].smr == 0x04000005u);
    CHECK(plan.routes[0].s2cr == 0x00020002u);
    CHECK(plan.routes[0].cb == 2u && plan.routes[0].ssid_unverified == 0u);

    CHECK(yudi_smmu_stream_plan(NULL, &plan) == YUDI_SMMU_ERR_INPUT);
    CHECK(yudi_smmu_stream_plan(&config, NULL) == YUDI_SMMU_ERR_INPUT);

    /* Missing geometry is a fixed error, never a default. */
    bad = config;
    bad.smr_count = 0u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_GEOMETRY);
    bad = config;
    bad.cb_count = 0u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_GEOMETRY);
    bad = config;
    bad.sid_bits = 0u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_GEOMETRY);
    bad = config;
    bad.cb_base = 0u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_GEOMETRY);

    /* Unsupported granule. */
    bad = config;
    bad.page_shift = 16u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_UNSUPPORTED);

    /* Capacity. */
    bad = config;
    bad.bank = 21u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_CAPACITY);
    bad = config;
    bad.smr_count = 3u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_CAPACITY);
    bad = config;
    bad.cb_count = 33u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_CAPACITY);

    /* Mapping negatives. */
    bad = config;
    bad.streams[1].slot = 0u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.streams[0].sid = 0x400u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.streams[0].mask = 0x800u;
    bad.streams[0].sid = 0x800u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.streams[1].sid = 0x400u;
    bad.streams[1].mask = 0u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.cba2r = 6u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    bad = config;
    bad.streams[0].ssid = 1u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_ROUTE);
    /* ssid_bits != 0 is accepted only as caller input and flagged. */
    bad = config;
    bad.ssid_bits = 4u;
    bad.streams[0].ssid = 1u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_OK);
    CHECK(plan.routes[0].ssid_unverified == 1u);
    CHECK(plan.routes[0].smr == ((UINT32_C(1) << 11) | 0x04000000u));
    bad = config;
    bad.ttbr0 = 0x80000001u;
    CHECK(yudi_smmu_stream_plan(&bad, &plan) == YUDI_SMMU_ERR_INPUT);
    return 0;
}

static int authorize(YudiGpuStage8Gate *gate, uint32_t domains)
{
    YudiGpuStage8Auth auth;

    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_STAGE8_AUTH_MAGIC;
    auth.version = YUDI_STAGE8_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE8_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE8_AUTH_TOKEN;
    return yudi_stage8_gate_authorize(gate, &auth);
}

static int test_lifecycle(void)
{
    YudiSmmuStreamConfig config = make_config();
    YudiSmmuStreamPlan plan;
    YudiSmmuDomain domain;
    YudiSmmuStreamIo io;
    YudiGpuStage8Gate gate;
    Fake fake;
    uint32_t generation;
    uint32_t retained = 99u;

    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);

    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(generation != 0u);
    CHECK(domain.state == YUDI_SMMU_DOMAIN_PLANNED);
    CHECK(yudi_smmu_stream_plan(&config, &plan) == YUDI_SMMU_OK);
    fake.w1c_offset = domain.plan.cb_page + YUDI_SMMU_CB_FSR;

    /* Default gate: every write entry refuses before any callback. */
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_ERR_AUTHORITY);
    CHECK(fake.table_count == 0u && fake.writes == 0u);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_attach(&domain, &io) == YUDI_SMMU_ERR_STATE);

    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    CHECK(fake.table_count == 4u);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_OK);
    CHECK(fake.writes == 14u && fake.tlb_calls == 1u);
    CHECK(domain.state == YUDI_SMMU_DOMAIN_PROGRAMMED);
    CHECK(yudi_smmu_domain_attach(&domain, &io) == YUDI_SMMU_OK);
    CHECK(domain.state == YUDI_SMMU_DOMAIN_ATTACHED);
    CHECK(yudi_smmu_domain_routes_observe(&domain, &io) == YUDI_SMMU_OK);

    /* Clean fault read: nothing pending. */
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_NO_FAULT);
    CHECK(domain.faults == 0u && domain.poisoned == 0u);

    CHECK(yudi_smmu_domain_detach(&domain, &io, generation + 1u) ==
          YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation + 1u, NULL) ==
          YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_detach(&domain, &io, generation) == YUDI_SMMU_OK);
    CHECK(domain.state == YUDI_SMMU_DOMAIN_DETACHED);
    CHECK(yudi_smmu_domain_detach(&domain, &io, generation) ==
          YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, &retained) ==
          YUDI_SMMU_OK);
    CHECK(retained == 0u && fake.table_count == 0u);
    CHECK(domain.magic == 0u && yudi_smmu_domain_generation(&domain) == 0u);
    return 0;
}

static int test_destroy_rules(void)
{
    YudiSmmuStreamConfig config = make_config();
    YudiSmmuDomain domain;
    YudiSmmuStreamIo io;
    YudiGpuStage8Gate gate;
    Fake fake;
    uint32_t generation;

    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    /* No free callback means the pages cannot be reclaimed here. */
    CHECK(yudi_smmu_domain_destroy(&domain, NULL, generation, NULL) ==
          YUDI_SMMU_ERR_RETAINED);
    CHECK(domain.magic == YUDI_SMMU_DOMAIN_MAGIC);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, NULL) ==
          YUDI_SMMU_OK);
    CHECK(fake.table_count == 0u);
    return 0;
}

static int test_error_injection(void)
{
    YudiSmmuStreamConfig config = make_config();
    YudiSmmuDomain domain;
    YudiSmmuStreamIo io;
    YudiGpuStage8Gate gate;
    Fake fake;
    uint32_t generation;
    uint32_t retained = 0u;
    uint32_t cb;

    /* Table allocation failure poisons and retains what was allocated. */
    memset(&fake, 0, sizeof(fake));
    fake.fail_alloc_at = 2;
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_ERR_IO);
    CHECK(domain.poisoned == 1u && domain.retained == 1u);
    CHECK(fake.table_count == 1u);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, &retained) ==
          YUDI_SMMU_OK);
    CHECK(retained == 1u && fake.table_count == 1u);

    /* A write failure mid-program poisons; no attach is possible after it. */
    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    fake.fail_write_at = 5;
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_ERR_IO);
    CHECK(domain.poisoned == 1u && domain.retained == 1u);
    CHECK(yudi_smmu_domain_attach(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, &retained) ==
          YUDI_SMMU_OK);
    CHECK(retained == 4u);

    /* ACTLR readback mismatch is an image error, not a silent success. */
    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    cb = domain.plan.cb_page;
    fake.corrupt_offset = cb + YUDI_SMMU_CB_ACTLR;
    fake.corrupt_xor = 1u;
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(domain.poisoned == 1u);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, &retained) ==
          YUDI_SMMU_OK);

    /* route readback mismatch poisons. */
    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_attach(&domain, &io) == YUDI_SMMU_OK);
    fake.corrupt_offset = YUDI_SMMU_GR0_S2CR(2);
    fake.corrupt_xor = 0x10000u;
    CHECK(yudi_smmu_domain_routes_observe(&domain, &io) ==
          YUDI_SMMU_ERR_STATE);
    CHECK(domain.poisoned == 1u);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, NULL) ==
          YUDI_SMMU_OK);
    return 0;
}

static int test_fault(void)
{
    YudiSmmuStreamConfig config = make_config();
    YudiSmmuDomain domain;
    YudiSmmuStreamIo io;
    YudiGpuStage8Gate gate;
    Fake fake;
    uint32_t generation;
    uint32_t cb;

    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    cb = domain.plan.cb_page;
    fake.w1c_offset = cb + YUDI_SMMU_CB_FSR;

    /* Faults are only attributable once the context is programmed. */
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_STATE);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_attach(&domain, &io) == YUDI_SMMU_OK);
    fake_store(&fake, YUDI_SMMU_GR0_SGFSR, 0x00000400u);
    fake_store(&fake, cb + YUDI_SMMU_CB_FSR, 0x00000040u);
    fake_store(&fake, cb + YUDI_SMMU_CB_FAR_LO, 0x12345000u);
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_FAULT);
    CHECK(domain.poisoned == 1u && domain.retained == 1u);
    CHECK(domain.faults == 1u && domain.fault.count == 1u);
    CHECK(domain.fault.sgfsr == 0x400u && domain.fault.fsr == 0x40u);
    CHECK(domain.fault.far_lo == 0x12345000u);
    CHECK(domain.fault.candidates == 0xfu);
    CHECK(domain.fault.sid_valid == 0u);

    /* A poisoned domain is never detached: writing S2CR while the fault cause
     * is unknown would hide it. No register write happens here. */
    {
        uint32_t before = fake.writes;

        CHECK(yudi_smmu_domain_detach(&domain, &io, generation) ==
              YUDI_SMMU_ERR_STATE);
        CHECK(fake.writes == before);
    }

    /* The first record is sticky; the count still grows. */
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_FAULT);
    CHECK(domain.fault.count == 2u && domain.faults == 2u);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, NULL) ==
          YUDI_SMMU_OK);
    CHECK(fake.table_count == 4u);

    /* An unreadable fault record poisons instead of reporting clean. */
    memset(&fake, 0, sizeof(fake));
    memset(&domain, 0, sizeof(domain));
    fake_io(&io, &fake);
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(authorize(&gate, YUDI_STAGE8_DOMAIN_SMMU) == YUDI_STAGE8_OK);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    generation = yudi_smmu_domain_generation(&domain);
    CHECK(yudi_smmu_domain_tables(&domain, &io) == YUDI_SMMU_OK);
    CHECK(yudi_smmu_domain_program(&domain, &io) == YUDI_SMMU_OK);
    fake.fail_read = 1;
    CHECK(yudi_smmu_domain_fault(&domain, &io) == YUDI_SMMU_ERR_IO);
    CHECK(domain.poisoned == 1u);
    CHECK(yudi_smmu_domain_destroy(&domain, &io, generation, NULL) ==
          YUDI_SMMU_OK);
    return 0;
}

static int test_lifecycle_guards(void)
{
    YudiSmmuStreamConfig config = make_config();
    YudiSmmuDomain domain;
    YudiSmmuDomain copy;
    YudiGpuStage8Gate gate;

    memset(&domain, 0, sizeof(domain));
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(yudi_smmu_domain_init(NULL, &gate, &config) == YUDI_SMMU_ERR_INPUT);
    CHECK(yudi_smmu_domain_init(&domain, NULL, &config) == YUDI_SMMU_ERR_INPUT);
    CHECK(yudi_smmu_domain_init(&domain, &gate, NULL) == YUDI_SMMU_ERR_INPUT);
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) == YUDI_SMMU_OK);
    /* Re-init of a live object, a by-value copy and a wiped object are all
     * refused; the issued generation only comes back from the reset owner. */
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) ==
          YUDI_SMMU_ERR_STATE);
    copy = domain;
    CHECK(yudi_smmu_domain_init(&copy, &gate, &config) == YUDI_SMMU_ERR_STATE);
    memset(&domain, 0, sizeof(domain));
    CHECK(yudi_smmu_domain_init(&domain, &gate, &config) ==
          YUDI_SMMU_ERR_STATE);
    return 0;
}

int main(void)
{
    if (test_plan()) return 1;
    if (test_lifecycle()) return 1;
    if (test_destroy_rules()) return 1;
    if (test_error_injection()) return 1;
    if (test_fault()) return 1;
    if (test_lifecycle_guards()) return 1;
    printf("PASS: stage8 multi-stream SMMU contract\n");
    return 0;
}
