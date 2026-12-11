/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Software MMIO fixture for the stage21 yudi GMU context policy. */
#include "yudi_smmu_context.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

#define BYTES 0x40000u
#define GR1 0x1000u
#define CB 0x22000u
#define SLOT 0u
#define SMR_AT (0x800u + 4u * SLOT)
#define S2CR_AT (0xc00u + 4u * SLOT)
#define FSR_FAULT 0xc00001feu

typedef struct {
    unsigned kind;
    size_t at;
    uint64_t value;
} Event;

typedef struct {
    uint64_t memory[BYTES / 8u];
    Event events[2048];
    size_t event_count;
    unsigned timeout;
    unsigned corrupt_actlr;
    unsigned delay_corrupt_actlr;
    unsigned fault_on_enable;
    unsigned fail_actlr_write;
    unsigned smr_corrupt_once;
    unsigned enabled_seen;
    unsigned delays;
} Fixture;

static Fixture f;
static ArmSmmu4KConfig table_config;
static ArmSmmu4KResult table_result;
static ArmSmmu4KContextConfig context_config;
static uint64_t tables[32 * 512];

static uint32_t get32(size_t at)
{
    uint32_t value;
    memcpy(&value, (unsigned char *)f.memory + at, sizeof(value));
    return value;
}

static void put32(size_t at, uint32_t value)
{
    memcpy((unsigned char *)f.memory + at, &value, sizeof(value));
}

static uint64_t get64(size_t at)
{
    uint64_t value;
    memcpy(&value, (unsigned char *)f.memory + at, sizeof(value));
    return value;
}

static void put64(size_t at, uint64_t value)
{
    memcpy((unsigned char *)f.memory + at, &value, sizeof(value));
}

static void record(unsigned kind, size_t at, uint64_t value)
{
    CHECK(f.event_count < sizeof(f.events) / sizeof(f.events[0]));
    CHECK(at < BYTES);
    f.events[f.event_count++] = (Event){kind, at, value};
}

static int read32(void *cookie, size_t at, uint32_t *value)
{
    CHECK(cookie == &f && !(at & 3u) && at <= BYTES - 4u);
    record(0, at, 0);
    if (at == CB + 0x7f4u && f.timeout) {
        *value = 1;
        return 0;
    }
    *value = get32(at);
    return 0;
}

static int read64(void *cookie, size_t at, uint64_t *value)
{
    CHECK(cookie == &f && !(at & 7u) && at <= BYTES - 8u);
    record(1, at, 0);
    *value = get64(at);
    return 0;
}

static int write32(void *cookie, size_t at, uint32_t value)
{
    CHECK(cookie == &f && !(at & 3u) && at <= BYTES - 4u);
    record(2, at, value);
    if (f.fail_actlr_write && at == CB + YUDI_SMMU_CB_ACTLR)
        return -1;
    if (at == CB + 0x58u) {
        put32(at, get32(at) & ~value); /* FSR is W1C. */
    } else if (at == CB + YUDI_SMMU_CB_ACTLR && f.corrupt_actlr) {
        put32(at, value ^ 1u);
    } else if (at == SMR_AT && f.smr_corrupt_once) {
        f.smr_corrupt_once = 0;
        put32(at, value ^ 1u);
    } else if (at == CB && (value & 1u)) {
        f.enabled_seen = 1;
        put32(at, value);
        if (f.fault_on_enable)
            put32(CB + 0x58u, 2);
    } else {
        put32(at, value);
    }
    return 0;
}

static int write64(void *cookie, size_t at, uint64_t value)
{
    CHECK(cookie == &f && !(at & 7u) && at <= BYTES - 8u);
    record(3, at, value);
    put64(at, value);
    return 0;
}

static int barrier(void *cookie)
{
    CHECK(cookie == &f);
    record(4, 0, 0);
    return 0;
}

static void delay_us(void *cookie, unsigned us)
{
    CHECK(cookie == &f);
    CHECK(us == YUDI_SMMU_CONTEXT_ACTLR_DELAY_US);
    ++f.delays;
    if (f.delay_corrupt_actlr)
        put32(CB + YUDI_SMMU_CB_ACTLR, 3);
}

static ArmSmmu4KIo raw_io(void)
{
    ArmSmmu4KIo io = {&f, BYTES, read32, read64, write32, write64, barrier};
    return io;
}

static void reset_fixture(void)
{
    memset(&f, 0, sizeof(f));
    put32(0x20, 0x4c017e18u);
    put32(0x24, 0x40000016u);
    put32(0x28, 0x00005511u);
    put32(0x00, 0x002f0406u);
    for (unsigned slot = 0; slot < YUDI_SMMU_MAX_SMR; ++slot)
        put32(0xc00u + 4u * slot, 0x00020000u);
    for (unsigned bank = 0; bank < 22; ++bank)
        put32(0x20000u + bank * 0x1000u + YUDI_SMMU_CB_ACTLR, 3);
}

static void build_tables(void)
{
    ArmSmmu4KRange range;
    memset(tables, 0, sizeof(tables));
    memset(&table_config, 0, sizeof(table_config));
    memset(&table_result, 0, sizeof(table_result));
    memset(&context_config, 0, sizeof(context_config));
    memset(&range, 0, sizeof(range));

    table_config.input_bits = 32;
    table_config.output_bits = 36;
    table_config.table_physical = UINT64_C(0x84a7a5000);
    table_config.leaf_budget = 128;
    range.iova = 0x4000;
    range.physical = UINT64_C(0x84a7c5000);
    range.bytes = 4096;
    range.permissions = ArmSmmu4KRead | ArmSmmu4KWrite |
                        ArmSmmu4KPrivileged;
    range.writeback = 0;
    range.shareability = 2;
    CHECK(ArmSmmu4KBuild(&table_config, &range, 1, tables, 32,
                         &table_result) == ArmSmmu4KSuccess);

    context_config.lower = &table_config;
    context_config.lower_tables = &table_result;
    context_config.id0 = 0x4c017e18u;
    context_config.id2 = 0x00005511u;
    context_config.asid = YUDI_SMMU_GMU_ASID;
    context_config.coherent_walk = 1;
    context_config.stall_on_fault = 0;
    context_config.continue_after_fault = 1;
}

static YudiSmmuAudit run_audit(void)
{
    YudiSmmuAuditIo io = {&f, read32};
    YudiSmmuAudit audit;
    CHECK(yudi_smmu_audit_run(&io, BYTES, &audit) == YUDI_SMMU_AUDIT_OK);
    CHECK(audit.phase == 5);
    return audit;
}

static size_t first_event(unsigned kind, size_t at)
{
    for (size_t i = 0; i < f.event_count; ++i)
        if (f.events[i].kind == kind && f.events[i].at == at)
            return i;
    fprintf(stderr, "missing event kind=%u at=%zx\n", kind, at);
    exit(1);
}

static size_t first_write_value(size_t at, uint32_t value)
{
    for (size_t i = 0; i < f.event_count; ++i)
        if (f.events[i].kind == 2 && f.events[i].at == at &&
            f.events[i].value == value)
            return i;
    fprintf(stderr, "missing write %zx <- %x\n", at, value);
    exit(1);
}

static size_t first_read_after(size_t at, size_t after)
{
    for (size_t i = after + 1; i < f.event_count; ++i)
        if (f.events[i].kind == 0 && f.events[i].at == at)
            return i;
    fprintf(stderr, "missing read %zx after %zu\n", at, after);
    exit(1);
}

static ArmSmmu4KStatus start(const YudiSmmuAudit *audit, unsigned asid,
                             YudiSmmuContextResult *result)
{
    ArmSmmu4KIo raw = raw_io();
    YudiSmmuContextIo io;
    CHECK(yudi_smmu_context_io_init(&io, &raw, NULL, NULL, delay_us) ==
          ArmSmmu4KSuccess);
    return yudi_smmu_context_start(&io, audit, YUDI_SMMU_GMU_BANK, SLOT,
                                   asid, &context_config, 4, result);
}

static void test_review_real_reset_state(void)
{
    YudiSmmuAudit audit = run_audit();
    unsigned slot = 99;

    CHECK(yudi_smmu_context_select(&audit, YUDI_SMMU_GMU_BANK,
                                    YUDI_SMMU_GMU_SID,
                                    YUDI_SMMU_GMU_MASK, &slot) ==
          ArmSmmu4KSuccess);
    CHECK(slot == 0);
    CHECK(yudi_smmu_context_review(&audit, YUDI_SMMU_GMU_BANK,
                                   YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) ==
          ArmSmmu4KSuccess);
    CHECK(yudi_smmu_context_review(&audit, 21, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) !=
          ArmSmmu4KSuccess);
    CHECK(yudi_smmu_context_review(&audit, 22, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) !=
          ArmSmmu4KSuccess);
    CHECK(yudi_smmu_context_review(&audit, 2, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 24) !=
          ArmSmmu4KSuccess);
    /* Invalid SMR SID bits do not overlap the requested route. */
    put32(SMR_AT, 0x00000005u);
    audit = run_audit();
    CHECK(yudi_smmu_context_review(&audit, 2, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) ==
          ArmSmmu4KSuccess);
}

static void test_review_refuses_route_conflict_and_occupied_bank(void)
{
    reset_fixture();
    put32(0x800u + 4u * 7u, 0x80000000u | YUDI_SMMU_GMU_SID);
    YudiSmmuAudit audit = run_audit();
    CHECK(yudi_smmu_context_review(&audit, 2, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) ==
          ArmSmmu4KOverlap);

    reset_fixture();
    put32(GR1 + YUDI_SMMU_GR1_CBAR(2), 0x1f300u);
    audit = run_audit();
    CHECK(yudi_smmu_context_review(&audit, 2, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) ==
          ArmSmmu4KBusy);

    reset_fixture();
    put32(CB + YUDI_SMMU_CB_FSR, 2);
    audit = run_audit();
    CHECK(yudi_smmu_context_review(&audit, 2, YUDI_SMMU_GMU_SID,
                                   YUDI_SMMU_GMU_MASK, 0) !=
          ArmSmmu4KSuccess);
}

static void test_gmu_must_be_quiesced_before_attach(void)
{
    CHECK(yudi_smmu_context_gmu_quiescent(1, 0, 0) == ArmSmmu4KSuccess);
    CHECK(yudi_smmu_context_gmu_quiescent(0, 0, 0) == ArmSmmu4KBusy);
    CHECK(yudi_smmu_context_gmu_quiescent(1, 0x100, 0) == ArmSmmu4KBusy);
    CHECK(yudi_smmu_context_gmu_quiescent(1, 0, 1) == ArmSmmu4KBusy);
}

static void test_asid_must_not_be_live_in_another_bank(void)
{
    YudiSmmuAudit audit = run_audit();
    CHECK(yudi_smmu_context_review_asid(&audit, YUDI_SMMU_GMU_ASID) ==
          ArmSmmu4KSuccess);

    /* Disabled banks' TTBR values are UNKNOWN and must not be treated as
     * live ASID owners. */
    put32(0x20000u + 0 * 0x1000u + YUDI_SMMU_CB_TTBR0_HI,
          YUDI_SMMU_GMU_ASID << 16);
    audit = run_audit();
    CHECK(yudi_smmu_context_review_asid(&audit, YUDI_SMMU_GMU_ASID) ==
          ArmSmmu4KSuccess);

    reset_fixture();
    put32(0x20000u + 0 * 0x1000u + YUDI_SMMU_CB_SCTLR, 1);
    put32(0x20000u + 0 * 0x1000u + YUDI_SMMU_CB_TTBR0_HI,
          YUDI_SMMU_GMU_ASID << 16);
    audit = run_audit();
    CHECK(yudi_smmu_context_review_asid(&audit, YUDI_SMMU_GMU_ASID) ==
          ArmSmmu4KBusy);
}

static void test_success_ordering_and_retention(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    memset(&result, 0xa5, sizeof(result));

    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KSuccess);
    CHECK(result.phase == YUDI_SMMU_CONTEXT_PHASE_DONE);
    CHECK(result.bank == 2 && result.slot == 0 && result.asid == 5);
    CHECK(result.actlr_before == 3);
    CHECK(result.actlr_after == YUDI_SMMU_GMU_ACTLR);
    CHECK(result.actlr_delayed == YUDI_SMMU_GMU_ACTLR);
    CHECK(result.context_enabled && result.attached);
    CHECK(!result.poisoned);
    CHECK(result.retain_resources && result.keep_cx);
    CHECK(result.program.tlb_synchronized);
    CHECK(result.streams.streams_verified == 1);
    CHECK(f.delays == 1);
    CHECK(get32(CB + YUDI_SMMU_CB_ACTLR) == YUDI_SMMU_GMU_ACTLR);
    CHECK(get32(CB + YUDI_SMMU_CB_SCTLR) & 1u);
    CHECK(get32(SMR_AT) == (0x80000000u | (YUDI_SMMU_GMU_MASK << 16) |
                            YUDI_SMMU_GMU_SID));
    CHECK(get32(S2CR_AT) == 2);

    const size_t clear = first_write_value(CB, 0);
    const size_t actlr = first_write_value(CB + YUDI_SMMU_CB_ACTLR,
                                           YUDI_SMMU_GMU_ACTLR);
    const size_t actlr_read = first_read_after(CB + YUDI_SMMU_CB_ACTLR,
                                               actlr);
    const size_t tlbi = first_write_value(CB + 0x610u,
                                          YUDI_SMMU_GMU_ASID);
    const size_t tlbsync = first_write_value(CB + 0x7f0u, UINT32_MAX);
    const size_t enable = first_write_value(CB, 0x1167u);
    const size_t s2cr = first_write_value(S2CR_AT, 2);
    const size_t smr = first_write_value(SMR_AT, get32(SMR_AT));
    CHECK(clear < actlr);
    CHECK(actlr < actlr_read);
    CHECK(actlr_read < tlbi);
    CHECK(tlbi < tlbsync);
    CHECK(tlbsync < enable);
    CHECK(enable < s2cr);
    CHECK(s2cr < smr);

    for (size_t i = 0; i < f.event_count; ++i) {
        if (f.events[i].kind != 2) continue;
        size_t at = f.events[i].at;
        if (at >= GR1 && at < GR1 + 0x900u) {
            CHECK(at == GR1 + YUDI_SMMU_GR1_CBA2R(2) ||
                  at == GR1 + YUDI_SMMU_GR1_CBAR(2));
        } else if (at >= 0x800u && at < 0xc00u) {
            CHECK(at == SMR_AT);
        } else if (at >= 0xc00u && at < 0x1000u) {
            CHECK(at == S2CR_AT);
        } else {
            CHECK(at >= CB && at < CB + 0x800u);
        }
    }
}

static void test_actlr_readback_mismatch_never_enables(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    f.corrupt_actlr = 1;
    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KStateMismatch);
    CHECK(!f.enabled_seen);
    CHECK(result.poisoned && result.retain_resources && result.keep_cx);
    CHECK(!result.context_enabled && !result.attached);
    CHECK(get32(CB + YUDI_SMMU_CB_SCTLR) == 0);
}

static void test_delayed_actlr_mismatch_never_enables(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    f.delay_corrupt_actlr = 1;
    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KStateMismatch);
    CHECK(!f.enabled_seen);
    CHECK(f.delays == 1);
    CHECK(result.actlr_after == YUDI_SMMU_GMU_ACTLR);
    CHECK(result.actlr_delayed == 3);
    CHECK(result.poisoned && result.retain_resources && result.keep_cx);
}

static void test_actlr_io_error_retains(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    f.fail_actlr_write = 1;
    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KIoError);
    CHECK(!f.enabled_seen);
    CHECK(result.poisoned && result.retain_resources && result.keep_cx);
}

static void test_tlb_timeout_retains_despite_kit_disable(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    f.timeout = 1;
    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KTimeout);
    CHECK(!f.enabled_seen);
    CHECK(result.program.must_retain_tables);
    CHECK(result.poisoned && result.retain_resources && result.keep_cx);
    CHECK(!result.attached);
}

static void test_enable_fault_does_not_attach_and_still_retains(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    f.fault_on_enable = 1;
    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KFault);
    CHECK(f.enabled_seen);
    CHECK(first_event(2, CB + 0x58u) < f.event_count);
    /* No stream mutation may be attempted after a context-enable fault. */
    for (size_t i = 0; i < f.event_count; ++i) {
        if (f.events[i].kind == 2)
            CHECK(f.events[i].at != SMR_AT && f.events[i].at != S2CR_AT);
    }
    CHECK(result.poisoned && result.retain_resources && result.keep_cx);
    CHECK(!result.attached);
}

static void test_attach_failure_poisons_and_retains(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    f.smr_corrupt_once = 1;
    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) ==
          ArmSmmu4KStateMismatch);
    CHECK(result.context_enabled);
    CHECK(!result.attached);
    CHECK(result.poisoned && result.retain_resources && result.keep_cx);
    CHECK(result.stream_state.poisoned);
}

static void test_stale_snapshot_is_reread_before_write(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    put32(CB + YUDI_SMMU_CB_SCTLR, 1);
    const size_t after_mutation = f.event_count;

    CHECK(start(&audit, YUDI_SMMU_GMU_ASID, &result) == ArmSmmu4KBusy);
    for (size_t i = after_mutation; i < f.event_count; ++i) {
        CHECK(f.events[i].kind != 2 && f.events[i].kind != 3);
    }
    CHECK(!result.retain_resources && !result.keep_cx);
}

static void test_invalid_asid_has_no_writes(void)
{
    YudiSmmuAudit audit = run_audit();
    YudiSmmuContextResult result;
    const size_t reads_before = f.event_count;
    CHECK(start(&audit, 0x10000, &result) == ArmSmmu4KArgument);
    CHECK(f.event_count == reads_before);
    CHECK(!result.retain_resources && !result.keep_cx);
}

int main(void)
{
    reset_fixture();
    build_tables();
    test_review_real_reset_state();
    test_review_refuses_route_conflict_and_occupied_bank();
    test_gmu_must_be_quiesced_before_attach();
    test_asid_must_not_be_live_in_another_bank();

    reset_fixture();
    test_success_ordering_and_retention();
    reset_fixture();
    test_actlr_readback_mismatch_never_enables();
    reset_fixture();
    test_delayed_actlr_mismatch_never_enables();
    reset_fixture();
    test_actlr_io_error_retains();
    reset_fixture();
    test_tlb_timeout_retains_despite_kit_disable();
    reset_fixture();
    test_enable_fault_does_not_attach_and_still_retains();
    reset_fixture();
    test_attach_failure_poisons_and_retains();
    reset_fixture();
    test_stale_snapshot_is_reread_before_write();
    reset_fixture();
    test_invalid_asid_has_no_writes();

    puts("PASS: yudi stage21 review, ACTLR evidence/order, context+SID5 "
         "attach, bounded failure and strict resource retention");
    puts("No hardware MMIO, active DMA, firmware load or CM3 release");
    return 0;
}
