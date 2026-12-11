/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_smmu_audit.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define REG_WORDS (YUDI_SMMU_WINDOW_BYTES / 4u)
#define CB_BASE 0x20000u
#define S2CB 2u

static uint32_t regs[REG_WORDS];
static unsigned fail_at_offset;
static unsigned read_calls;

static int fake_read(void *cookie, size_t offset, uint32_t *value)
{
    (void)cookie;
    assert((offset & 3u) == 0);
    assert(offset < YUDI_SMMU_WINDOW_BYTES);
    ++read_calls;
    if (fail_at_offset && offset == fail_at_offset) return 1;
    *value = regs[offset / 4u];
    return 0;
}

static YudiSmmuAuditIo io = {NULL, fake_read};

static uint32_t id0_legacy(void)
{
    return (1u << 30) | (1u << 27) | (11u << 9) | 24u;
}

static uint32_t id1(void)
{
    /* NUMPAGENDXB=4 -> 32 pages; 21 CBs, 2 stage-2 banks, 4 KiB pages. */
    return (4u << 28) | (S2CB << 16) | YUDI_SMMU_FDT_NUM_CB;
}

static uint32_t id2(void)
{
    return (1u << 12) | (2u << 8) | (2u << 4) | 2u;
}

static void reset_regs(void)
{
    memset(regs, 0, sizeof(regs));
    regs[YUDI_SMMU_GR0_ID0 / 4u] = id0_legacy();
    regs[YUDI_SMMU_GR0_ID1 / 4u] = id1();
    regs[YUDI_SMMU_GR0_ID2 / 4u] = id2();
    regs[YUDI_SMMU_GR0_SCR0 / 4u] = 0x406u;
    fail_at_offset = 0;
    read_calls = 0;
}

static void set_route(unsigned slot, uint32_t sid, uint32_t mask,
                      unsigned cb, unsigned fault)
{
    regs[YUDI_SMMU_GR0_SMR(slot) / 4u] =
        (1u << 31) | (mask << 16) | sid;
    regs[YUDI_SMMU_GR0_S2CR(slot) / 4u] =
        (fault ? (2u << 16) : 0u) | cb;
}

static void test_decode(void)
{
    YudiSmmuGeometry g;

    assert(yudi_smmu_decode(id0_legacy(), id1(), id2(),
                            YUDI_SMMU_WINDOW_BYTES, &g) ==
           YUDI_SMMU_AUDIT_OK);
    assert(g.smr_count == 24 && g.cb_count == 21);
    assert(g.page_shift == 12 && g.numpage == 32);
    assert(g.cb_base == CB_BASE);
    assert(g.sid_bits == 11 && g.exids == 0);
    assert(g.input_bits == 40 && g.output_bits == 40);
    assert(g.format_4k && g.s1_translation && g.stream_matching);

    uint32_t exids = id0_legacy() | (1u << 8);
    assert(yudi_smmu_decode(exids, id1(), id2(), YUDI_SMMU_WINDOW_BYTES,
                            &g) == YUDI_SMMU_AUDIT_OK);
    assert(g.exids == 1 && g.sid_bits == 16);

    assert(yudi_smmu_decode(id0_legacy(), id1() | (1u << 31), id2(),
                            YUDI_SMMU_WINDOW_BYTES, &g) ==
           YUDI_SMMU_AUDIT_UNSUPPORTED); /* 64K stride exceeds window */

    assert(yudi_smmu_decode(id0_legacy() | 25u, id1(), id2(),
                            YUDI_SMMU_WINDOW_BYTES, &g) ==
           YUDI_SMMU_AUDIT_UNSUPPORTED);
    assert(yudi_smmu_decode(id0_legacy(), (id1() & ~0xffu) | 33u, id2(),
                            YUDI_SMMU_WINDOW_BYTES, &g) ==
           YUDI_SMMU_AUDIT_UNSUPPORTED);
    assert(yudi_smmu_decode(id0_legacy(), id1(), id2() & ~(1u << 12),
                            YUDI_SMMU_WINDOW_BYTES, &g) ==
           YUDI_SMMU_AUDIT_UNSUPPORTED);
    assert(yudi_smmu_decode(id0_legacy(), id1(), id2(), 0x10000u, &g) ==
           YUDI_SMMU_AUDIT_UNSUPPORTED);
    assert(yudi_smmu_decode(id0_legacy(), id1(), id2(),
                            YUDI_SMMU_WINDOW_BYTES, NULL) ==
           YUDI_SMMU_AUDIT_INVALID);
}

static void test_empty_audit(void)
{
    YudiSmmuAudit a;

    reset_regs();
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_OK);
    assert(a.phase == 5 && a.global_policy_ok && !a.global_fault);
    assert(a.route_count == 24 && a.bank_count == 21);
    assert(a.target_overlaps == 0 && a.target_exact == 0);
    assert(a.available_slots == 0); /* reset model leaves S2CR at 0 */
    assert(a.available_banks == 21);
    assert(a.occupied_banks == 0 && a.enabled_banks == 0 &&
           a.faulted_banks == 0);
    assert(a.reads == 3 + 5 + 24 * 2 + 21 * 14);
    assert(a.banks[0].stage2 == 1 && a.banks[1].stage2 == 1);
    assert(a.banks[2].stage2 == 0 && a.banks[20].stage2 == 0);

    assert(yudi_smmu_audit_run(NULL, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_INVALID);
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, NULL) ==
           YUDI_SMMU_AUDIT_INVALID);
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES + 4, &a) ==
           YUDI_SMMU_AUDIT_INVALID);
}

static void test_routes_and_banks(void)
{
    YudiSmmuAudit a;

    reset_regs();
    set_route(0, 5, 0x400, 3, 0); /* exact GMU masked target */
    set_route(1, 0, 0x400, 4, 1); /* faulted user target */
    regs[YUDI_SMMU_GR0_SMR(1) / 4u] = 0; /* invalid SMR: reset/fault state */
    set_route(2, 0x1000, 0x400, 3, 0); /* foreign SID, same CB */
    regs[0x1000u / 4u + YUDI_SMMU_GR1_CBAR(3) / 4u] = 0x1f300u;
    regs[0x1000u / 4u + YUDI_SMMU_GR1_CBA2R(3) / 4u] = 1u;
    regs[(CB_BASE + 3 * 0x1000 + YUDI_SMMU_CB_SCTLR) / 4u] = 1u;
    regs[(CB_BASE + 3 * 0x1000 + YUDI_SMMU_CB_FSR) / 4u] = 2u;
    regs[(CB_BASE + 3 * 0x1000 + YUDI_SMMU_CB_TTBR0_LO) / 4u] = 0x90000000u;
    regs[(CB_BASE + 3 * 0x1000 + YUDI_SMMU_CB_TTBR0_HI) / 4u] = 7u;

    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_OK);
    assert(a.target_overlaps == 1); /* faulted invalid SMR has no SID set */
    assert(a.target_exact == 1); /* only the valid exact GMU route */
    assert(a.routes[0].valid && !a.routes[0].faulted);
    assert(a.routes[0].target_overlap && a.routes[0].target_index == 3);
    assert(a.routes[0].sid == 5 && a.routes[0].mask == 0x400 &&
           a.routes[0].cb == 3);
    assert(a.routes[1].faulted && a.routes[1].available &&
           !a.routes[1].target_overlap);
    assert(!a.routes[2].target_overlap);
    assert(a.available_banks == 20);
    assert(a.occupied_banks == 1 && a.enabled_banks == 1 &&
           a.faulted_banks == 1);
    assert(a.banks[3].enabled && a.banks[3].faulted &&
           a.banks[3].cbar == 0x1f300u && a.banks[3].ttbr0_hi == 7u);
}

static void test_exids_and_global_fault(void)
{
    YudiSmmuAudit a;

    reset_regs();
    regs[YUDI_SMMU_GR0_ID0 / 4u] |= 1u << 8;
    regs[YUDI_SMMU_GR0_SCR0 / 4u] |= 1u << 3;
    /* EXIDS validity lives in S2CR bit10. */
    regs[YUDI_SMMU_GR0_SMR(5) / 4u] = (0x400u << 16) | 5u;
    regs[YUDI_SMMU_GR0_S2CR(5) / 4u] = (1u << 10) | 5u;
    regs[YUDI_SMMU_GR0_SGFSR / 4u] = 1u;
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_OK);
    assert(a.global_fault && a.global_policy_ok);
    assert(a.routes[5].valid && a.routes[5].target_overlap);
    assert(a.target_exact == 1);

    regs[YUDI_SMMU_GR0_SCR0 / 4u] &= ~(1u << 3);
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_OK);
    assert(!a.global_policy_ok);
}

static void test_read_failure_is_partial(void)
{
    YudiSmmuAudit a;

    reset_regs();
    fail_at_offset = YUDI_SMMU_GR0_S2CR(7);
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_IO);
    assert(a.phase == 3 && a.route_count == 24);
    assert(a.routes[6].slot == 6);

    reset_regs();
    fail_at_offset = CB_BASE + 9 * 0x1000 + YUDI_SMMU_CB_FAR_HI;
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_IO);
    assert(a.phase == 4 && a.bank_count == 21);
}

static void test_real_reset_routes_and_unknown_cb(void)
{
    YudiSmmuAudit a;
    reset_regs();
    regs[YUDI_SMMU_GR0_ID1 / 4u] = 0x40000016u;
    regs[YUDI_SMMU_GR0_ID2 / 4u] = 0x00005511u;
    regs[YUDI_SMMU_GR0_SCR0 / 4u] = 0x002f0406u;
    for (unsigned i = 0; i < 24; ++i)
        regs[YUDI_SMMU_GR0_S2CR(i) / 4u] = 0x00020000u;
    /* Disabled banks may expose arbitrary UNKNOWN values here. */
    for (unsigned bank = 0; bank < 22; ++bank) {
        const size_t page = CB_BASE + bank * 0x1000u;
        regs[(page + YUDI_SMMU_CB_SCTLR) / 4u] = 0x3effe306u;
        regs[(page + YUDI_SMMU_CB_TCR) / 4u] = 0x79bf6efbu;
        regs[(page + YUDI_SMMU_CB_TTBR0_LO) / 4u] = 0xefffeffbu;
        regs[(page + YUDI_SMMU_CB_TTBR0_HI) / 4u] = 0xfffdffeau;
    }
    assert(yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &a) ==
           YUDI_SMMU_AUDIT_OK);
    assert(a.route_count == 24 && a.bank_count == 22);
    assert(a.target_overlaps == 0 && a.target_exact == 0);
    assert(a.available_slots == 24 && a.available_banks == 21);
    assert(a.occupied_banks == 0 && a.enabled_banks == 0 &&
           a.faulted_banks == 0 && a.global_policy_ok);
    assert(!a.banks[21].fdt_eligible && !a.banks[21].available);
}

static void test_real_yudi_ids(void)
{
    YudiSmmuGeometry g;
    assert(yudi_smmu_decode(0x4c017e18u, 0x40000016u, 0x00005511u,
                            YUDI_SMMU_WINDOW_BYTES, &g) ==
           YUDI_SMMU_AUDIT_OK);
    assert(g.smr_count == 24 && g.cb_count == 22);
    assert(g.sid_bits == 15 && g.exids == 0 && g.cttw == 1);
    assert(g.page_shift == 12 && g.numpage == 32 && g.cb_base == 0x20000u);
    assert(g.input_bits == 48 && g.output_bits == 36);
    assert(g.format_4k && g.s1_translation && g.stream_matching);
}

static void test_targets(void)
{
    unsigned sid, mask;
    assert(yudi_smmu_target_count() == 4);
    for (unsigned i = 0; i < 4; ++i) {
        assert(yudi_smmu_target(i, &sid, &mask) == 0);
        assert(mask == 0x400 && !(sid & mask));
    }
    assert(yudi_smmu_target(3, &sid, &mask) == 0 && sid == 5);
    assert(yudi_smmu_target(4, &sid, &mask) == -1);
}

int main(void)
{
    test_decode();
    test_empty_audit();
    test_routes_and_banks();
    test_exids_and_global_fault();
    test_read_failure_is_partial();
    test_real_reset_routes_and_unknown_cb();
    test_real_yudi_ids();
    test_targets();
    puts("PASS: yudi SMMU read-only geometry/ownership audit");
    return 0;
}
