// SPDX-License-Identifier: BSD-2-Clause-Patent
// Yudi QUP0 SE4 DMA: plan a single exact stream route into the bypass context
// already owned by UFS. This is deliberately a planner, not a general SMMU
// allocator: no masked SMR, no bank reassignment and no global SMMU writes.
#ifndef YUDI_SMMU_BYPASS_H
#define YUDI_SMMU_BYPASS_H
#include <stdint.h>

struct yudi_smmu_regs {
    void *ctx;
    uint32_t (*read)(void *ctx, uint32_t offset);
};

struct yudi_smmu_plan {
    unsigned slot;
    unsigned bank;
    unsigned pages;
    int reuse;
    const char *error;
};

static inline unsigned yudi_smmu_ipa_bits(uint32_t encoding)
{
    switch (encoding & 15u) {
    case 0: return 32;
    case 1: return 36;
    case 2: return 40;
    case 3: return 42;
    case 4: return 44;
    case 5: return 48;
    default: return 0;
    }
}

// C179 observed IDR0=4c017e71, IDR1=6000004b, IDR2=00005111:
// 113 SMR groups, 75 CBs, 128 global pages, all stage-1 input/output widths
// at least 36 bits. UFS slot112 uses bank74 with CBAR=00010000, CBA2R=1,
// SCTLR=0. The caller must pass its actual physical DMA range and must not
// use this planner for addresses outside the reported SMMU output widths.
static inline struct yudi_smmu_plan yudi_plan_qup_bypass(
    const struct yudi_smmu_regs *io, uint16_t sid, uint64_t dma, uint64_t bytes)
{
    struct yudi_smmu_plan plan = {0xffffffffu, 74, 0, 0, 0};
    if (!io || !io->read || !bytes) {
        plan.error = "invalid arguments";
        return plan;
    }
    const uint32_t idr0 = io->read(io->ctx, 0x20);
    const uint32_t idr1 = io->read(io->ctx, 0x24);
    const uint32_t idr2 = io->read(io->ctx, 0x28);
    const unsigned groups = idr0 & 0xffu;
    const unsigned banks = idr1 & 0xffu;
    plan.pages = 1u << (((idr1 >> 28) & 7u) + 1);
    if (!(idr0 & (1u << 30)) || !(idr2 & (1u << 12))) {
        plan.error = "AArch64 stage 1 unsupported";
        return plan;
    }
    if ((idr1 >> 31) || groups != 113 || banks != 75 || plan.pages != 128 ||
        (plan.pages + banks) * 0x1000u > 0xd0000u) {
        plan.error = "unexpected SMMU geometry";
        return plan;
    }
    for (unsigned shift = 0; shift <= 8; shift += 4) {
        const unsigned bits = yudi_smmu_ipa_bits(idr2 >> shift);
        if (!bits || dma >= (UINT64_C(1) << bits) ||
            bytes > (UINT64_C(1) << bits) - dma) {
            plan.error = "DMA exceeds SMMU address width";
            return plan;
        }
    }

    int ufs_found = 0;
    for (unsigned i = 0; i < groups; ++i) {
        const uint32_t smr = io->read(io->ctx, 0x800 + 4 * i);
        const uint32_t s2cr = io->read(io->ctx, 0xc00 + 4 * i);
        const uint32_t mask = (smr >> 16) & 0x7fffu;
        const unsigned type = (s2cr >> 16) & 3u;
        const unsigned bank = s2cr & 0xffu;
        if (!(smr & 0x80000000u)) {
            if (plan.slot == 0xffffffffu) plan.slot = i;
            continue;
        }
        if (!mask && (smr & 0xffffu) == 0x0e0u && type == 0 && bank == plan.bank) {
            ufs_found = 1;
        }
        if ((((smr ^ sid) & 0xffffu) & ~mask) != 0) continue;
        // Any valid overlapping route is a conflict, including the exact SID
        // already mapped to UFS. Reuse is allowed only for this QUP SID and
        // only when its match is exact and points at the selected bank.
        if (mask || type != 0 || bank != plan.bank) {
            plan.error = "conflicting QUP stream mapping";
            return plan;
        }
        if (plan.reuse) {
            plan.error = "duplicate QUP stream mapping";
            return plan;
        }
        plan.slot = i;
        plan.reuse = 1;
    }
    if (!ufs_found) {
        plan.error = "UFS bypass context not found";
        return plan;
    }
    const uint32_t cbar = io->read(io->ctx, 0x1000 + 4 * plan.bank);
    const uint32_t cba2r = io->read(io->ctx, 0x1800 + 4 * plan.bank);
    const uint32_t sctlr = io->read(io->ctx, (plan.pages + plan.bank) * 0x1000);
    if (cbar != 0x00010000u || cba2r != 1u || sctlr != 0) {
        plan.error = "UFS bank is not in the expected bypass state";
        return plan;
    }
    if (plan.slot == 0xffffffffu) {
        plan.error = "no free stream-match slot";
        return plan;
    }
    return plan;
}

#endif
