/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_smmu_audit.h"

#include <stdbool.h>

#define BIT(n) (UINT32_C(1) << (n))
#define GENMASK(hi, lo) ((BIT((hi) + 1) - 1u) & ~(BIT(lo) - 1u))

static const struct {
    unsigned sid;
    unsigned mask;
} kTargets[YUDI_SMMU_TARGET_ROUTES] = {
    {0, 0x400}, {1, 0x400}, {2, 0x400}, {5, 0x400},
};

unsigned yudi_smmu_target_count(void)
{
    return YUDI_SMMU_TARGET_ROUTES;
}

int yudi_smmu_target(unsigned index, unsigned *sid, unsigned *mask)
{
    if (index >= YUDI_SMMU_TARGET_ROUTES || !sid || !mask) return -1;
    *sid = kTargets[index].sid;
    *mask = kTargets[index].mask;
    return 0;
}

static void zero(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

static unsigned width_bits(unsigned code)
{
    static const uint8_t bits[6] = {32, 36, 40, 42, 44, 48};
    return code < 6 ? bits[code] : 0;
}

int yudi_smmu_decode(uint32_t id0, uint32_t id1, uint32_t id2,
                     size_t register_bytes, YudiSmmuGeometry *g)
{
    if (!g) return YUDI_SMMU_AUDIT_INVALID;
    zero(g, sizeof(*g));

    g->id0 = id0;
    g->id1 = id1;
    g->id2 = id2;
    g->smr_count = id0 & 0xffu;
    g->cb_count = id1 & 0xffu;
    g->exids = (id0 >> 8) & 1u;
    g->s1_translation = !!(id0 & BIT(30));
    g->stream_matching = !!(id0 & BIT(27));
    g->cttw = !!(id0 & BIT(14));
    g->sid_bits = g->exids ? 16 : (id0 >> 9) & 0xfu;
    g->page_shift = (id1 & BIT(31)) ? 16 : 12;
    /* Linux: size = 1 << (NUMPAGENDXB + 1); numpage = size for the CB base. */
    g->numpage = 1u << (((id1 >> 28) & 7u) + 1u);
    g->cb_base = (uint64_t)g->numpage << g->page_shift;
    g->input_bits = width_bits((id2 >> 8) & 0xfu);
    g->output_bits = width_bits((id2 >> 4) & 0xfu);
    g->format_4k = !!(id2 & BIT(12));

    if (!g->smr_count || g->smr_count > YUDI_SMMU_MAX_SMR ||
        !g->cb_count || g->cb_count > YUDI_SMMU_MAX_CB ||
        g->cb_count > g->numpage || !g->s1_translation ||
        !g->stream_matching || !g->format_4k ||
        g->input_bits < 32 || g->output_bits < 32 ||
        g->sid_bits < 10 || g->sid_bits > 16)
        return YUDI_SMMU_AUDIT_UNSUPPORTED;

    const uint64_t stride = UINT64_C(1) << g->page_shift;
    const uint64_t cb_end = g->cb_base + (uint64_t)g->cb_count * stride;
    if (cb_end > register_bytes || register_bytes > YUDI_SMMU_WINDOW_BYTES)
        return YUDI_SMMU_AUDIT_UNSUPPORTED;
    if (g->cb_base + 0x804u > register_bytes)
        return YUDI_SMMU_AUDIT_UNSUPPORTED;
    /* The last CB must expose at least through FSR/FAR. */
    if (cb_end < 0x68u || cb_end - stride + 0x68u > register_bytes)
        return YUDI_SMMU_AUDIT_UNSUPPORTED;
    if (0xc00u + 4u * g->smr_count > register_bytes)
        return YUDI_SMMU_AUDIT_UNSUPPORTED;
    return YUDI_SMMU_AUDIT_OK;
}

static int read32(const YudiSmmuAuditIo *io, YudiSmmuAudit *out,
                  size_t offset, uint32_t *value)
{
    ++out->reads;
    return io->read32(io->cookie, offset, value) ? YUDI_SMMU_AUDIT_IO
                                                  : YUDI_SMMU_AUDIT_OK;
}

static int route_overlaps_target(const YudiSmmuRoute *route, unsigned target)
{
    const unsigned sid = kTargets[target].sid;
    const unsigned mask = kTargets[target].mask;
    /* Canonical masked-SMR set intersection: no differing bit outside the
     * union of the two masks. */
    return ((route->sid ^ sid) & ~(route->mask | mask)) == 0;
}

int yudi_smmu_audit_run(const YudiSmmuAuditIo *io, size_t register_bytes,
                        YudiSmmuAudit *out)
{
    if (!out) return YUDI_SMMU_AUDIT_INVALID;
    zero(out, sizeof(*out));
    if (!io || !io->read32 || register_bytes > YUDI_SMMU_WINDOW_BYTES)
        return YUDI_SMMU_AUDIT_INVALID;

    uint32_t id0 = 0, id1 = 0, id2 = 0;
    out->phase = 1;
    int rc = read32(io, out, YUDI_SMMU_GR0_ID0, &id0);
    if (rc) return rc;
    rc = read32(io, out, YUDI_SMMU_GR0_ID1, &id1);
    if (rc) return rc;
    rc = read32(io, out, YUDI_SMMU_GR0_ID2, &id2);
    if (rc) return rc;
    rc = yudi_smmu_decode(id0, id1, id2, register_bytes, &out->geometry);
    if (rc) return rc;

    out->phase = 2;
    rc = read32(io, out, YUDI_SMMU_GR0_SCR0, &out->scr0);
    if (rc) return rc;
    rc = read32(io, out, YUDI_SMMU_GR0_SGFSR, &out->sgfsr);
    if (rc) return rc;
    rc = read32(io, out, YUDI_SMMU_GR0_SGFSYNR0, &out->sgfsynr0);
    if (rc) return rc;
    rc = read32(io, out, YUDI_SMMU_GR0_SGFSYNR1, &out->sgfsynr1);
    if (rc) return rc;
    rc = read32(io, out, YUDI_SMMU_GR0_TLBGSTATUS, &out->tlbgstatus);
    if (rc) return rc;
    out->global_fault = out->sgfsr != 0;
    out->global_policy_ok =
        (out->scr0 & 0x407u) == 0x406u &&
        !!((out->scr0 & BIT(3)) != 0) == out->geometry.exids;

    out->phase = 3;
    out->route_count = out->geometry.smr_count;
    for (unsigned i = 0; i < out->geometry.smr_count; ++i) {
        YudiSmmuRoute *r = &out->routes[i];
        r->slot = i;
        rc = read32(io, out, YUDI_SMMU_GR0_SMR(i), &r->smr);
        if (rc) return rc;
        rc = read32(io, out, YUDI_SMMU_GR0_S2CR(i), &r->s2cr);
        if (rc) return rc;
        r->valid = out->geometry.exids ? !!(r->s2cr & BIT(10))
                                       : !!(r->smr & BIT(31));
        r->sid = (uint16_t)(r->smr & 0xffffu);
        r->mask = (uint16_t)((r->smr >> 16) &
                             (out->geometry.exids ? 0xffffu : 0x7fffu));
        r->faulted = ((r->s2cr >> 16) & 3u) == 2u;
        /* The reset state is SMR.V=0 and S2CR.TYPE=FAULT. Such a slot is
         * blocked but owned by no stream/bank and can be programmed. SID
         * bits in an invalid SMR are ignored for overlap accounting. */
        r->available = !r->valid && r->faulted;
        if (r->available) ++out->available_slots;
        r->cb = r->s2cr & 0xffu;
        r->target_index = YUDI_SMMU_TARGET_ROUTES;
        if (r->valid) {
            for (unsigned t = 0; t < YUDI_SMMU_TARGET_ROUTES; ++t) {
                if (route_overlaps_target(r, t)) {
                    r->target_overlap = 1;
                    if (r->target_index == YUDI_SMMU_TARGET_ROUTES)
                        r->target_index = t;
                }
            }
            if (r->target_overlap) ++out->target_overlaps;
            if (r->valid && !r->faulted) {
                for (unsigned t = 0; t < YUDI_SMMU_TARGET_ROUTES; ++t) {
                    if (r->sid == kTargets[t].sid &&
                        r->mask == kTargets[t].mask) {
                        ++out->target_exact;
                        break;
                    }
                }
            }
        }
    }

    out->phase = 4;
    out->bank_count = out->geometry.cb_count;
    const uint64_t stride = UINT64_C(1) << out->geometry.page_shift;
    const size_t gr1 = (size_t)stride;
    const uint32_t s2cb = (id1 >> 16) & 0xffu;
    for (unsigned bank = 0; bank < out->geometry.cb_count; ++bank) {
        YudiSmmuBank *b = &out->banks[bank];
        const size_t page = (size_t)(out->geometry.cb_base +
                                     (uint64_t)bank * stride);
        b->bank = bank;
        b->stage2 = bank < s2cb;
#define RD_GR1(field, off)                                                    \
        do {                                                                  \
            rc = read32(io, out, (off), &b->field);                           \
            if (rc) return rc;                                                \
        } while (0)
#define RD_CB(field, off)                                                     \
        do {                                                                  \
            rc = read32(io, out, page + (off), &b->field);                    \
            if (rc) return rc;                                                \
        } while (0)
        RD_GR1(cbar, gr1 + YUDI_SMMU_GR1_CBAR(bank));
        RD_GR1(cba2r, gr1 + YUDI_SMMU_GR1_CBA2R(bank));
        RD_CB(sctlr, YUDI_SMMU_CB_SCTLR);
        RD_CB(actlr, YUDI_SMMU_CB_ACTLR);
        RD_CB(tcr2, YUDI_SMMU_CB_TCR2);
        RD_CB(ttbr0_lo, YUDI_SMMU_CB_TTBR0_LO);
        RD_CB(ttbr0_hi, YUDI_SMMU_CB_TTBR0_HI);
        RD_CB(ttbr1_lo, YUDI_SMMU_CB_TTBR1_LO);
        RD_CB(ttbr1_hi, YUDI_SMMU_CB_TTBR1_HI);
        RD_CB(tcr, YUDI_SMMU_CB_TCR);
        RD_CB(mair0, YUDI_SMMU_CB_MAIR0);
        RD_CB(fsr, YUDI_SMMU_CB_FSR);
        RD_CB(far_lo, YUDI_SMMU_CB_FAR_LO);
        RD_CB(far_hi, YUDI_SMMU_CB_FAR_HI);
#undef RD_GR1
#undef RD_CB
        b->fdt_eligible = bank < YUDI_SMMU_FDT_NUM_CB;
        b->enabled = !!(b->sctlr & BIT(0));
        b->faulted = b->fsr != 0;
        /* Disabled context registers other than M and fault status are
         * UNKNOWN until programmed. CBAR/CBA2R=0 plus M=0/FSR=0 is the
         * kit's required pre-programming state; TCR/TTBR/MAIR are not
         * evidence of another owner. */
        b->available = b->fdt_eligible && !b->enabled && !b->faulted &&
                       !b->cbar && !b->cba2r;
        if (b->available) ++out->available_banks;
        if (b->enabled || b->cbar || b->cba2r)
            ++out->occupied_banks;
        if (b->enabled) ++out->enabled_banks;
        if (b->faulted) ++out->faulted_banks;
    }
    out->phase = 5;
    return YUDI_SMMU_AUDIT_OK;
}
