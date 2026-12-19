/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_smmu_streams.h"

#include <stddef.h>

/* Context-bank page offsets that the audit header does not model. The values
 * are the same architectural offsets used by yudi_smmu_context.c; they are
 * repeated here so this module stays independent of that file's internals. */
#define YUDI_SMMU_CB_MAIR1 0x3cu
#define YUDI_SMMU_CB_TLBIASID 0x610u
#define YUDI_SMMU_CB_TLBSYNC 0x7f0u
#define YUDI_SMMU_CB_TLBSTATUS 0x7f4u

#define YUDI_SMMU_PAGE 0x1000u
#define YUDI_SMMU_LIMIT (UINT64_C(1) << 48)
#define YUDI_SMMU_PROGRAM_WRITES 14u
#define YUDI_SMMU_LIVE_MAX 8u

typedef struct {
    YudiSmmuDomain *domain;
    uint32_t generation;
} YudiSmmuLive;

static YudiSmmuLive smmu_live[YUDI_SMMU_LIVE_MAX];
static uint32_t smmu_lifecycle_counter;

static void smmu_zero(void *destination, size_t bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static int smmu_slot_find(const YudiSmmuDomain *domain)
{
    for (unsigned i = 0; i < YUDI_SMMU_LIVE_MAX; ++i)
        if (smmu_live[i].domain == domain) return (int)i;
    return -1;
}

static int smmu_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_SMMU_LIVE_MAX; ++i)
        if (!smmu_live[i].domain) return (int)i;
    return -1;
}

static uint32_t smmu_next_generation(void)
{
    ++smmu_lifecycle_counter;
    if (smmu_lifecycle_counter == 0) ++smmu_lifecycle_counter;
    return smmu_lifecycle_counter;
}

static int smmu_is_fresh(const YudiSmmuDomain *domain)
{
    return !domain->magic && !domain->generation && !domain->state &&
           !domain->poisoned && !domain->retained && !domain->faults &&
           !domain->gate && !domain->table_count;
}

static int smmu_range_ok(uint64_t address, uint64_t bytes, uint64_t limit)
{
    return address < limit && bytes <= limit - address;
}

static uint32_t smmu_stream_id(const YudiSmmuStreamConfig *config,
                               const YudiSmmuStreamSpec *stream)
{
    return stream->sid | (stream->ssid << config->sid_bits);
}

/* Two masked routes overlap unless a care bit separates them. */
static int smmu_routes_overlap(const YudiSmmuStreamConfig *config,
                               const YudiSmmuStreamSpec *a,
                               const YudiSmmuStreamSpec *b)
{
    uint32_t care = ~(a->mask | b->mask);
    return ((smmu_stream_id(config, a) ^ smmu_stream_id(config, b)) & care) == 0;
}

static int smmu_geometry_ok(const YudiSmmuStreamConfig *config)
{
    uint32_t stride;

    if (!config->smr_count || !config->cb_count || !config->sid_bits)
        return YUDI_SMMU_ERR_GEOMETRY;
    if (config->smr_count > YUDI_SMMU_MAX_SMR ||
        config->cb_count > YUDI_SMMU_MAX_CB)
        return YUDI_SMMU_ERR_CAPACITY;
    if (config->sid_bits > 16u || config->ssid_bits > 8u ||
        config->sid_bits + config->ssid_bits > 16u)
        return YUDI_SMMU_ERR_GEOMETRY;
    /* Only the audited 4 KiB, single-stage shape is supported. */
    if (config->page_shift != 12u) return YUDI_SMMU_ERR_UNSUPPORTED;
    if (config->cb_base < YUDI_SMMU_PAGE ||
        (config->cb_base & (YUDI_SMMU_PAGE - 1u)) != 0u ||
        config->cb_base >= YUDI_SMMU_WINDOW_BYTES)
        return YUDI_SMMU_ERR_GEOMETRY;
    stride = UINT32_C(1) << config->page_shift;
    if (config->bank >= config->cb_count) return YUDI_SMMU_ERR_CAPACITY;
    if ((uint64_t)config->cb_base + (uint64_t)config->bank * stride +
            YUDI_SMMU_PAGE >
        YUDI_SMMU_WINDOW_BYTES)
        return YUDI_SMMU_ERR_GEOMETRY;
    return YUDI_SMMU_OK;
}

int yudi_smmu_stream_plan(const YudiSmmuStreamConfig *config,
                          YudiSmmuStreamPlan *plan)
{
    uint32_t stride;
    int rc;

    if (!config || !plan) return YUDI_SMMU_ERR_INPUT;
    rc = smmu_geometry_ok(config);
    if (rc != YUDI_SMMU_OK) return rc;
    if (!config->stream_count || config->stream_count > YUDI_SMMU_STREAM_MAX)
        return YUDI_SMMU_ERR_INPUT;
    if (config->stream_count > config->smr_count) return YUDI_SMMU_ERR_CAPACITY;
    if (!config->asid || config->asid > 0xffffu) return YUDI_SMMU_ERR_INPUT;
    if (!config->tcr || !config->tcr2 || !config->mair0)
        return YUDI_SMMU_ERR_INPUT;
    if (!config->ttbr0 || (config->ttbr0 & (YUDI_SMMU_PAGE - 1u)) != 0u ||
        !smmu_range_ok(config->ttbr0, YUDI_SMMU_PAGE, YUDI_SMMU_LIMIT))
        return YUDI_SMMU_ERR_INPUT;
    if (config->ttbr1 &&
        ((config->ttbr1 & (YUDI_SMMU_PAGE - 1u)) != 0u ||
         !smmu_range_ok(config->ttbr1, YUDI_SMMU_PAGE, YUDI_SMMU_LIMIT)))
        return YUDI_SMMU_ERR_INPUT;
    if (!config->cbar || (config->cbar & 0xfffff000u) == 0u)
        return YUDI_SMMU_ERR_GEOMETRY;
    /* CBA2R[15:0] carries the ASID of this stage-1 context. */
    if ((config->cba2r & 0xffffu) != config->asid) return YUDI_SMMU_ERR_ROUTE;

    smmu_zero(plan, sizeof(*plan));
    stride = UINT32_C(1) << config->page_shift;
    plan->bank = config->bank;
    plan->asid = config->asid;
    plan->cb_page = config->cb_base + config->bank * stride;
    plan->gr1_page = stride;
    plan->cbar = config->cbar;
    plan->cba2r = config->cba2r;
    plan->actlr = config->actlr;
    plan->tcr = config->tcr;
    plan->tcr2 = config->tcr2;
    plan->mair0 = config->mair0;
    plan->mair1 = config->mair1;
    plan->ttbr0 = config->ttbr0;
    plan->ttbr1 = config->ttbr1;
    plan->writes = YUDI_SMMU_PROGRAM_WRITES;
    plan->tables = YUDI_SMMU_STREAM_LEVELS;

    for (uint32_t i = 0; i < config->stream_count; ++i) {
        const YudiSmmuStreamSpec *stream = &config->streams[i];
        YudiSmmuStreamRoute *route = &plan->routes[i];
        uint32_t limit = UINT32_C(1) << config->sid_bits;
        uint32_t ssid_limit = config->ssid_bits
                                  ? (UINT32_C(1) << config->ssid_bits)
                                  : 1u;

        if (stream->slot >= config->smr_count) return YUDI_SMMU_ERR_CAPACITY;
        if (stream->sid >= limit || stream->mask >= limit) return YUDI_SMMU_ERR_ROUTE;
        if (stream->sid & stream->mask) return YUDI_SMMU_ERR_ROUTE;
        if (stream->ssid >= ssid_limit || stream->ssid_mask >= ssid_limit)
            return YUDI_SMMU_ERR_ROUTE;
        if (stream->ssid & stream->ssid_mask) return YUDI_SMMU_ERR_ROUTE;
        if (!config->ssid_bits && (stream->ssid || stream->ssid_mask))
            return YUDI_SMMU_ERR_ROUTE;
        for (uint32_t j = 0; j < i; ++j) {
            if (config->streams[j].slot == stream->slot)
                return YUDI_SMMU_ERR_ROUTE;
            if (smmu_routes_overlap(config, &config->streams[j], stream))
                return YUDI_SMMU_ERR_ROUTE;
        }
        route->slot = stream->slot;
        route->sid = stream->sid;
        route->mask = stream->mask;
        route->ssid = stream->ssid;
        route->ssid_mask = stream->ssid_mask;
        route->smr = smmu_stream_id(config, stream) | (stream->mask << 16);
        route->s2cr = (YUDI_SMMU_STREAM_S2CR_TRANSLATE << 16) |
                      (config->bank & 0xffu);
        route->cb = config->bank;
        route->ssid_unverified = config->ssid_bits ? 1u : 0u;
        plan->route_count = i + 1u;
    }
    return YUDI_SMMU_OK;
}

int yudi_smmu_domain_init(YudiSmmuDomain *domain, YudiGpuStage8Gate *gate,
                          const YudiSmmuStreamConfig *config)
{
    YudiSmmuStreamPlan plan;
    int rc;
    int slot;

    if (!domain || !gate || !config) return YUDI_SMMU_ERR_INPUT;
    rc = yudi_smmu_stream_plan(config, &plan);
    if (rc != YUDI_SMMU_OK) return rc;
    slot = smmu_slot_find(domain);
    if (slot >= 0) return YUDI_SMMU_ERR_STATE;
    if (!smmu_is_fresh(domain)) return YUDI_SMMU_ERR_STATE;
    slot = smmu_slot_free();
    if (slot < 0) return YUDI_SMMU_ERR_STATE;
    smmu_zero(domain, sizeof(*domain));
    domain->magic = YUDI_SMMU_DOMAIN_MAGIC;
    domain->generation = smmu_next_generation();
    domain->state = YUDI_SMMU_DOMAIN_PLANNED;
    domain->gate = gate;
    domain->config = *config;
    domain->plan = plan;
    smmu_live[slot].domain = domain;
    smmu_live[slot].generation = domain->generation;
    return YUDI_SMMU_OK;
}

static int smmu_live_ok(const YudiSmmuDomain *domain, int *slot)
{
    int found;

    if (!domain || domain->magic != YUDI_SMMU_DOMAIN_MAGIC) return 0;
    found = smmu_slot_find(domain);
    if (found < 0) return 0;
    if (domain->generation != smmu_live[found].generation) return 0;
    if (slot) *slot = found;
    return 1;
}

static int smmu_poison(YudiSmmuDomain *domain)
{
    domain->poisoned = 1u;
    domain->retained = 1u;
    return 0;
}

int yudi_smmu_domain_tables(YudiSmmuDomain *domain,
                            const YudiSmmuStreamIo *io)
{
    if (!domain || !io || !io->alloc_table) return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, NULL) || domain->poisoned)
        return YUDI_SMMU_ERR_STATE;
    if (domain->state != YUDI_SMMU_DOMAIN_PLANNED) return YUDI_SMMU_ERR_STATE;
    if (!yudi_stage8_gate_domain(domain->gate, YUDI_STAGE8_DOMAIN_SMMU))
        return YUDI_SMMU_ERR_AUTHORITY;
    for (uint32_t level = 0; level < domain->plan.tables; ++level) {
        uint64_t phys = 0;
        if (io->alloc_table(io->cookie, level, &phys)) {
            smmu_poison(domain);
            return YUDI_SMMU_ERR_IO;
        }
        if (!phys || (phys & (YUDI_SMMU_PAGE - 1u)) != 0u ||
            !smmu_range_ok(phys, YUDI_SMMU_PAGE, YUDI_SMMU_LIMIT)) {
            smmu_poison(domain);
            return YUDI_SMMU_ERR_IO;
        }
        for (uint32_t i = 0; i < domain->table_count; ++i) {
            if (domain->tables[i] == phys) {
                smmu_poison(domain);
                return YUDI_SMMU_ERR_IO;
            }
        }
        domain->tables[domain->table_count++] = phys;
    }
    domain->state = YUDI_SMMU_DOMAIN_TABLES;
    return YUDI_SMMU_OK;
}

/* Every write below is reached only after the authority check above it. */
static int smmu_write(const YudiSmmuStreamIo *io, uint32_t offset,
                      uint32_t value, uint32_t *writes)
{
    if (io->write32(io->cookie, offset, value)) return YUDI_SMMU_ERR_IO;
    if (writes) ++*writes;
    return YUDI_SMMU_OK;
}

int yudi_smmu_domain_program(YudiSmmuDomain *domain,
                             const YudiSmmuStreamIo *io)
{
    const YudiSmmuStreamPlan *p;
    uint32_t cb;
    uint32_t writes = 0;
    uint32_t sctlr = 0, actlr = 0;
    int rc;

    if (!domain || !io || !io->read32 || !io->write32 || !io->tlb_invalidate)
        return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, NULL) || domain->poisoned)
        return YUDI_SMMU_ERR_STATE;
    if (domain->state != YUDI_SMMU_DOMAIN_TABLES) return YUDI_SMMU_ERR_STATE;
    if (!yudi_stage8_gate_domain(domain->gate, YUDI_STAGE8_DOMAIN_SMMU))
        return YUDI_SMMU_ERR_AUTHORITY;

    p = &domain->plan;
    cb = p->cb_page;
    /* GR1_CBAR/CBA2R are GR1-relative; add the GR1 page offset. */
    rc = smmu_write(io, p->gr1_page + YUDI_SMMU_GR1_CBAR(p->bank), p->cbar,
                    &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, p->gr1_page + YUDI_SMMU_GR1_CBA2R(p->bank),
                        p->cba2r, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_SCTLR, 0u, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_TCR2, p->tcr2, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_TCR, p->tcr, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_TTBR0_LO,
                        (uint32_t)p->ttbr0, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_TTBR0_HI,
                        (uint32_t)(p->ttbr0 >> 32), &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_TTBR1_LO,
                        (uint32_t)p->ttbr1, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_TTBR1_HI,
                        (uint32_t)(p->ttbr1 >> 32), &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_MAIR0, p->mair0, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_MAIR1, p->mair1, &writes);
    /* FSR is write-one-to-clear; writing 1 clears any stale fault. */
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_FSR, 1u, &writes);
    if (rc == YUDI_SMMU_OK)
        rc = smmu_write(io, cb + YUDI_SMMU_CB_ACTLR, p->actlr, &writes);
    if (rc == YUDI_SMMU_OK) {
        if (io->tlb_invalidate(io->cookie, p->asid)) rc = YUDI_SMMU_ERR_IO;
    }
    if (rc == YUDI_SMMU_OK &&
        smmu_write(io, cb + YUDI_SMMU_CB_TLBSYNC, UINT32_MAX, &writes) !=
            YUDI_SMMU_OK)
        rc = YUDI_SMMU_ERR_IO;
    if (rc != YUDI_SMMU_OK) {
        smmu_poison(domain);
        return rc;
    }
    if (io->read32(io->cookie, cb + YUDI_SMMU_CB_SCTLR, &sctlr) ||
        io->read32(io->cookie, cb + YUDI_SMMU_CB_ACTLR, &actlr)) {
        smmu_poison(domain);
        return YUDI_SMMU_ERR_IO;
    }
    /* The image must be complete while the context is still disabled. */
    if (sctlr != 0u || actlr != p->actlr) {
        smmu_poison(domain);
        return YUDI_SMMU_ERR_STATE;
    }
    domain->plan.writes = writes;
    domain->state = YUDI_SMMU_DOMAIN_PROGRAMMED;
    return YUDI_SMMU_OK;
}

int yudi_smmu_domain_attach(YudiSmmuDomain *domain,
                            const YudiSmmuStreamIo *io)
{
    if (!domain || !io || !io->write32) return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, NULL) || domain->poisoned)
        return YUDI_SMMU_ERR_STATE;
    if (domain->state != YUDI_SMMU_DOMAIN_PROGRAMMED)
        return YUDI_SMMU_ERR_STATE;
    if (!yudi_stage8_gate_domain(domain->gate, YUDI_STAGE8_DOMAIN_SMMU))
        return YUDI_SMMU_ERR_AUTHORITY;
    for (uint32_t i = 0; i < domain->plan.route_count; ++i) {
        const YudiSmmuStreamRoute *r = &domain->plan.routes[i];
        if (smmu_write(io, YUDI_SMMU_GR0_SMR(r->slot), r->smr, NULL) !=
                YUDI_SMMU_OK ||
            smmu_write(io, YUDI_SMMU_GR0_S2CR(r->slot), r->s2cr, NULL) !=
                YUDI_SMMU_OK) {
            smmu_poison(domain);
            return YUDI_SMMU_ERR_IO;
        }
    }
    domain->state = YUDI_SMMU_DOMAIN_ATTACHED;
    return YUDI_SMMU_OK;
}

int yudi_smmu_domain_routes_observe(YudiSmmuDomain *domain,
                                    const YudiSmmuStreamIo *io)
{
    if (!domain || !io || !io->read32) return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, NULL) || domain->poisoned)
        return YUDI_SMMU_ERR_STATE;
    if (domain->state != YUDI_SMMU_DOMAIN_ATTACHED) return YUDI_SMMU_ERR_STATE;
    for (uint32_t i = 0; i < domain->plan.route_count; ++i) {
        const YudiSmmuStreamRoute *r = &domain->plan.routes[i];
        uint32_t smr = 0, s2cr = 0;
        if (io->read32(io->cookie, YUDI_SMMU_GR0_SMR(r->slot), &smr) ||
            io->read32(io->cookie, YUDI_SMMU_GR0_S2CR(r->slot), &s2cr)) {
            smmu_poison(domain);
            return YUDI_SMMU_ERR_IO;
        }
        if (smr != r->smr || s2cr != r->s2cr) {
            smmu_poison(domain);
            return YUDI_SMMU_ERR_STATE;
        }
    }
    return YUDI_SMMU_OK;
}

int yudi_smmu_domain_fault(YudiSmmuDomain *domain,
                           const YudiSmmuStreamIo *io)
{
    YudiSmmuFaultRecord record;
    uint32_t sgfsr = 0, sgfsynr0 = 0, sgfsynr1 = 0, fsr = 0, far_lo = 0,
             far_hi = 0;
    uint32_t cb;

    if (!domain || !io || !io->read32) return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, NULL)) return YUDI_SMMU_ERR_STATE;
    /* Only a programmed context can attribute a bank fault. */
    if (domain->state != YUDI_SMMU_DOMAIN_PROGRAMMED &&
        domain->state != YUDI_SMMU_DOMAIN_ATTACHED)
        return YUDI_SMMU_ERR_STATE;
    cb = domain->plan.cb_page;
    if (io->read32(io->cookie, YUDI_SMMU_GR0_SGFSR, &sgfsr) ||
        io->read32(io->cookie, YUDI_SMMU_GR0_SGFSYNR0, &sgfsynr0) ||
        io->read32(io->cookie, YUDI_SMMU_GR0_SGFSYNR1, &sgfsynr1) ||
        io->read32(io->cookie, cb + YUDI_SMMU_CB_FSR, &fsr) ||
        io->read32(io->cookie, cb + YUDI_SMMU_CB_FAR_LO, &far_lo) ||
        io->read32(io->cookie, cb + YUDI_SMMU_CB_FAR_HI, &far_hi)) {
        /* An unreadable fault record is untrustworthy: retain, never retry. */
        smmu_poison(domain);
        return YUDI_SMMU_ERR_IO;
    }
    if (!sgfsr && !fsr && !sgfsynr0 && !sgfsynr1) return YUDI_SMMU_ERR_NO_FAULT;

    smmu_zero(&record, sizeof(record));
    record.sgfsr = sgfsr;
    record.sgfsynr0 = sgfsynr0;
    record.sgfsynr1 = sgfsynr1;
    record.fsr = fsr;
    record.far_lo = far_lo;
    record.far_hi = far_hi;
    record.attributed = 1u;
    /* FSR/FAR name the bound bank; reconstructing the SID from them is not
     * supported, so the record lists the candidate routes and keeps sid_valid
     * clear instead of guessing. */
    for (uint32_t i = 0; i < domain->plan.route_count; ++i)
        if (domain->plan.routes[i].cb == domain->plan.bank)
            record.candidates |= UINT32_C(1) << i;
    if (domain->fault.count == 0) domain->fault = record;
    ++domain->fault.count;
    ++domain->faults;
    smmu_poison(domain);
    return YUDI_SMMU_ERR_FAULT;
}

int yudi_smmu_domain_detach(YudiSmmuDomain *domain,
                            const YudiSmmuStreamIo *io, uint32_t generation)
{
    int slot = -1;

    if (!domain || !io || !io->write32) return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, &slot) || generation == 0u ||
        generation != smmu_live[slot].generation)
        return YUDI_SMMU_ERR_STATE;
    if (domain->state != YUDI_SMMU_DOMAIN_ATTACHED)
        return YUDI_SMMU_ERR_STATE;
    /* A fault (or a failed program/tables step) leaves the domain poisoned:
     * detaching would write S2CR while the cause is still unknown, so the
     * reset owner keeps the context and no register is written here. */
    if (domain->poisoned || domain->retained) return YUDI_SMMU_ERR_STATE;
    if (!yudi_stage8_gate_domain(domain->gate, YUDI_STAGE8_DOMAIN_SMMU))
        return YUDI_SMMU_ERR_AUTHORITY;
    for (uint32_t i = 0; i < domain->plan.route_count; ++i) {
        const YudiSmmuStreamRoute *r = &domain->plan.routes[i];
        if (smmu_write(io, YUDI_SMMU_GR0_S2CR(r->slot), 0u, NULL) !=
            YUDI_SMMU_OK) {
            smmu_poison(domain);
            return YUDI_SMMU_ERR_IO;
        }
    }
    domain->state = YUDI_SMMU_DOMAIN_DETACHED;
    return YUDI_SMMU_OK;
}

int yudi_smmu_domain_destroy(YudiSmmuDomain *domain, const YudiSmmuStreamIo *io,
                             uint32_t generation, uint32_t *retained_tables)
{
    int slot = -1;

    if (retained_tables) *retained_tables = 0;
    if (!domain) return YUDI_SMMU_ERR_INPUT;
    if (!smmu_live_ok(domain, &slot) || generation == 0u ||
        generation != smmu_live[slot].generation)
        return YUDI_SMMU_ERR_STATE;
    if (domain->poisoned || domain->retained) {
        /* The reset owner takes the retained pages; freeing them here would
         * claim a quiescence this module cannot prove. */
        if (retained_tables) *retained_tables = domain->table_count;
    } else if (domain->table_count) {
        if (!io || !io->free_table) return YUDI_SMMU_ERR_RETAINED;
        for (uint32_t i = 0; i < domain->table_count; ++i) {
            if (io->free_table(io->cookie, i, domain->tables[i])) {
                smmu_poison(domain);
                return YUDI_SMMU_ERR_IO;
            }
        }
    }
    smmu_zero(domain, sizeof(*domain));
    smmu_live[slot].domain = 0;
    smmu_live[slot].generation = 0;
    return YUDI_SMMU_OK;
}

uint32_t yudi_smmu_domain_generation(const YudiSmmuDomain *domain)
{
    if (!domain || domain->magic != YUDI_SMMU_DOMAIN_MAGIC) return 0u;
    return domain->generation;
}
