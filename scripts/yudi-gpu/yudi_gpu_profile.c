/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gpu_profile.h"

#include <stddef.h>

static const YudiGpuWindow kWindows[YUDI_GPU_WINDOW_COUNT] = {
    {"kgsl_3d0_reg_memory", 0x03d00000ull, 0x40000u},
    {"gmu", 0x03d68000ull, 0x37000u},
    {"gmu_pdc", 0x0b290000ull, 0x10000u},
    {"gmu_ao_blk_dec0", 0x03d40000ull, 0x10000u},
    {"gpu:rscc", 0x03d50000ull, 0x10000u},
    {"kgsl-smmu", 0x03da0000ull, 0x40000u},
};

const YudiGpuWindow *yudi_gpu_stock_window(unsigned role)
{
    return role < YUDI_GPU_WINDOW_COUNT ? &kWindows[role] : NULL;
}

static int valid(const YudiGpuWindow *range)
{
    /* base + size may equal 2^64 (one past the final valid byte), but must
     * not wrap below that. Subtraction keeps the endpoint representable. */
    return range != NULL && range->size != 0 &&
           range->size - 1 <= UINT64_MAX - range->base;
}

int yudi_gpu_range_contains(const YudiGpuWindow *outer, const YudiGpuWindow *inner)
{
    if (!valid(outer) || !valid(inner) || inner->base < outer->base) return 0;
    uint64_t relative = inner->base - outer->base;
    if (relative > outer->size) return 0;
    return inner->size <= outer->size - relative;
}

int yudi_gpu_ranges_overlap(const YudiGpuWindow *a, const YudiGpuWindow *b)
{
    if (!valid(a) || !valid(b)) return 0;
    if (a->base <= b->base)
        return b->base - a->base < a->size;
    return a->base - b->base < b->size;
}

int yudi_gpu_kgsl_word_address(unsigned role, uint32_t word,
                               uint64_t *physical, uint32_t *offset)
{
    const uint64_t kgsl_base = 0x03d00000ull;
    const YudiGpuWindow *window;
    uint64_t address, relative;

    if (!physical || !offset ||
        (role != YUDI_GPU_WINDOW_GPU && role != YUDI_GPU_WINDOW_GMU))
        return -1;
    window = yudi_gpu_stock_window(role);
    if (!valid(window) || word > UINT32_MAX / 4u) return -1;
    address = kgsl_base + (uint64_t)word * 4u;
    if (address < window->base || address >= window->base + window->size)
        return -1;
    relative = address - window->base;
    if (relative > UINT32_MAX - 3u) return -1;
    *physical = address;
    *offset = (uint32_t)relative;
    return 0;
}

void yudi_gpu_decode_gdsc(uint32_t value, YudiGpuGdsc *out)
{
    if (!out) return;
    out->pwr_on = !!(value & YUDI_GPU_GDSC_PWR_ON);
    out->hw_control = !!(value & YUDI_GPU_GDSC_HW_CONTROL);
    out->sw_collapse = !!(value & YUDI_GPU_GDSC_SW_COLLAPSE);
}

void yudi_gpu_decode_branch(uint32_t value, YudiGpuBranch *out)
{
    if (!out) return;
    out->enable = !!(value & YUDI_GPU_BRANCH_ENABLE);
    out->clock_off = !!(value & YUDI_GPU_BRANCH_CLK_OFF);
    /* clk_branch2_is_enabled() for BRANCH_HALT: off bit clear or the
     * NOC-FSM-on special value. The observed GMU branches use plain bits. */
    out->ready = out->enable && !out->clock_off;
}

void yudi_gpu_decode_rcg(uint32_t cmd, uint32_t cfg, YudiGpuRcgSnapshot *out)
{
    if (!out) return;
    out->root_off = !!(cmd & YUDI_GPU_RCG_ROOT_OFF);
    out->root_en = !!(cmd & YUDI_GPU_RCG_ROOT_EN);
    out->update = !!(cmd & YUDI_GPU_RCG_UPDATE);
    out->dirty_cfg = !!(cmd & YUDI_GPU_RCG_DIRTY_CFG);
    out->src_sel = (cfg & YUDI_GPU_RCG_SRC_SEL_MASK) >> YUDI_GPU_RCG_SRC_SEL_SHIFT;
    out->src_div = cfg & YUDI_GPU_RCG_SRC_DIV_MASK;
    out->mode = (cfg & YUDI_GPU_RCG_MODE_MASK) >> YUDI_GPU_RCG_MODE_SHIFT;
    out->hw_clk_ctrl = !!(cfg & YUDI_GPU_RCG_HW_CLK_CTRL);
}

int yudi_gpu_smmu_decode(uint32_t phandle, uint32_t id, uint32_t mask,
                         YudiGpuSmmuRoute *out)
{
    if (!out || phandle != 0x221 || id > 0xffff || mask > 0xffff) return -1;
    out->phandle = phandle;
    out->id = id;
    out->mask = mask;
    /* Legacy SMMUv2 SMR: VALID bit 31, MASK[31:16], ID[15:0].
     * EXIDS mode is a separate future platform decision. */
    out->legacy_smr = 0x80000000u | (mask << 16) | id;
    return 0;
}

int yudi_gpu_smmu_route(unsigned role, YudiGpuSmmuRoute *out)
{
    static const uint16_t ids[YUDI_GPU_SMMU_ROLE_COUNT] = {0, 1, 2, 5};
    if (role >= YUDI_GPU_SMMU_ROLE_COUNT) return -1;
    return yudi_gpu_smmu_decode(0x221, ids[role], 0x400, out);
}

int yudi_gpu_smmu_matches(const YudiGpuSmmuRoute *route, uint32_t sid)
{
    if (!route || sid > 0xffff) return 0;
    return ((sid ^ route->id) & ~route->mask) == 0;
}

int yudi_gpu_smmu_smr_relation(const YudiGpuSmmuRoute *existing,
                               const YudiGpuSmmuRoute *next)
{
    if (!existing || !next || existing->phandle != next->phandle ||
        existing->id > 0xffff || existing->mask > 0xffff ||
        next->id > 0xffff || next->mask > 0xffff)
        return YUDI_GPU_SMR_INVALID;

    /* Linux: (next.mask & existing.mask) == next.mask and no ID bit
     * differing outside existing.mask means existing covers all of next. */
    if ((next->mask & existing->mask) == next->mask &&
        !((next->id ^ existing->id) & ~existing->mask))
        return YUDI_GPU_SMR_REUSE;

    /* Two masked sets intersect iff there is no ID difference outside the
     * union of ignored bits. Any other overlap is ambiguous and rejected. */
    if (!((next->id ^ existing->id) & ~(existing->mask | next->mask)))
        return YUDI_GPU_SMR_CONFLICT;

    return YUDI_GPU_SMR_NEW_SLOT;
}
