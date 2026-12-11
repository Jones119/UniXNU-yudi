/* Host tests for the pinned yudi GPU resource/decode profile only. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "yudi_gpu_profile.h"

static void test_stock_windows_and_simplified_subrange(void)
{
    const YudiGpuWindow *gpu = yudi_gpu_stock_window(YUDI_GPU_WINDOW_GPU);
    const YudiGpuWindow *ao = yudi_gpu_stock_window(YUDI_GPU_WINDOW_AO);
    const YudiGpuWindow *rscc = yudi_gpu_stock_window(YUDI_GPU_WINDOW_RSCC);
    const YudiGpuWindow *gmu = yudi_gpu_stock_window(YUDI_GPU_WINDOW_GMU);
    YudiGpuWindow simplified = {
        "simplified-gmu", YUDI_GPU_SIMPLIFIED_GMU_BASE,
        YUDI_GPU_SIMPLIFIED_GMU_SIZE
    };

    assert(gpu && ao && rscc && gmu);
    assert(gpu->base == 0x03d00000ull && gpu->size == 0x40000);
    assert(ao->base == 0x03d40000ull && ao->size == 0x10000);
    assert(rscc->base == 0x03d50000ull && rscc->size == 0x10000);
    assert(gmu->base == 0x03d68000ull && gmu->size == 0x37000);
    assert(yudi_gpu_range_contains(gmu, &simplified));
    assert(simplified.base == 0x03d6a000ull);
    assert(simplified.base + simplified.size == gmu->base + gmu->size);
    assert(!yudi_gpu_range_contains(gmu, ao));
    assert(!yudi_gpu_range_contains(gmu, rscc));
    assert(!yudi_gpu_ranges_overlap(ao, rscc));
    assert(!yudi_gpu_ranges_overlap(gpu, ao));
    assert(!yudi_gpu_ranges_overlap(gmu, rscc));
    assert(yudi_gpu_range_contains(gmu, NULL) == 0);
    YudiGpuWindow overflow = {"overflow", UINT64_MAX - 3, 8};
    assert(yudi_gpu_ranges_overlap(&overflow, gpu) == 0);
    YudiGpuWindow ends_at_limit = {"ends-at-2^64", UINT64_MAX - 7, 8};
    assert(yudi_gpu_ranges_overlap(&ends_at_limit, &ends_at_limit));
    assert(yudi_gpu_range_contains(&ends_at_limit, &ends_at_limit));
    assert(!yudi_gpu_range_contains(&ends_at_limit, &overflow));
    assert(yudi_gpu_stock_window(YUDI_GPU_WINDOW_COUNT) == NULL);
}

static void test_gpucc_offsets_and_reset_indices(void)
{
    assert(YUDI_GPUCC_CX_GDSCR == 0x9108);
    assert(YUDI_GPUCC_CX_HW_CTRL == 0x953c);
    assert(YUDI_GPUCC_GX_GDSCR == 0x905c);
    assert(YUDI_GPUCC_GX_DOMAIN_MISC3 == 0x9504);
    assert(YUDI_GPUCC_CX_GMU_CLK == 0x913c);
    assert(YUDI_GPUCC_GX_GMU_CLK == 0x90bc);
    assert(YUDI_GPUCC_GMU_RCG_CMD == 0x9318);
    assert(YUDI_GPUCC_GMU_RCG_CFG == 0x931c);
    assert(YUDI_GPUCC_XO_RCG_CMD == 0x9010);
    assert(YUDI_GPUCC_XO_RCG_CFG == 0x9014);
    assert(YUDI_GPUCC_AHB_CLK == 0x911c);
    assert(YUDI_GPUCC_CXO_CLK == 0x9144);
    assert(YUDI_GPUCC_HUB_CX_INT_CLK == 0x9148);
    assert(YUDI_GPUCC_HLOS1_SMMU_CLK == 0x7000);
    assert(YUDI_GPUCC_CX_BCR == 0x9104);
    assert(YUDI_GPUCC_GMU_BCR == 0x9314);
    assert(YUDI_GPUCC_GX_BCR == 0x9058);
    assert(YUDI_GPUCC_FREQ_LIMITER_BCR == 0x9538);

    assert(YUDI_GPUCC_CLK_CX_GMU == 4);
    assert(YUDI_GPUCC_CLK_CXO == 7);
    assert(YUDI_GPUCC_CLK_GX_GMU == 16);
    assert(YUDI_GPUCC_CLK_HLOS1_SMMU == 18);
    assert(YUDI_GPUCC_RESET_CX_BCR == 1);
    assert(YUDI_GPUCC_RESET_GMU_BCR == 5);
    assert(YUDI_GPUCC_RESET_GX_BCR == 6);
    assert(YUDI_GPUCC_RESET_FREQ_LIMITER == 8);
}

static void test_d1d23de3_gdsc_and_branch_values(void)
{
    YudiGpuGdsc gdsc;
    YudiGpuBranch branch;
    YudiGpuRcgSnapshot rcg;

    yudi_gpu_decode_gdsc(0x0022f001u, &gdsc);
    assert(gdsc.sw_collapse == 1);
    assert(gdsc.hw_control == 0);
    assert(gdsc.pwr_on == 0);
    /* The stock CX node can poll 0x953c instead. This raw GDSCR value alone
     * does not establish the authoritative power status. */
    yudi_gpu_decode_gdsc(0x00000000u, &gdsc);
    assert(gdsc.sw_collapse == 0 && gdsc.pwr_on == 0);

    assert((0x003c0001u & YUDI_GPU_GMEM_CLAMP_IO) != 0);
    assert((0x003c0000u & YUDI_GPU_GMEM_CLAMP_IO) == 0);

    yudi_gpu_decode_branch(0x80002221u, &branch);
    assert(branch.enable == 1);
    assert(branch.clock_off == 1);
    assert(branch.ready == 0);
    yudi_gpu_decode_branch(0x80000000u, &branch);
    assert(branch.enable == 0 && branch.clock_off == 1 && branch.ready == 0);
    yudi_gpu_decode_branch(0x00000001u, &branch);
    assert(branch.enable == 1 && branch.clock_off == 0 && branch.ready == 1);

    yudi_gpu_decode_rcg(0x80000000u, 0x00000000u, &rcg);
    assert(rcg.root_off == 1);
    assert(rcg.update == 0 && rcg.dirty_cfg == 0);
    assert(rcg.src_sel == 0 && rcg.src_div == 0);
    assert(rcg.mode == 0 && rcg.hw_clk_ctrl == 0);
    yudi_gpu_decode_rcg(0x00000000u, 0x00000000u, &rcg);
    assert(rcg.root_off == 0 && rcg.root_en == 0);
    yudi_gpu_decode_rcg(0x00000013u, 0x00100510u, &rcg);
    assert(rcg.update == 1 && rcg.root_en == 1);
    assert(rcg.src_sel == 5 && rcg.src_div == 0x10);
    assert(rcg.hw_clk_ctrl == 1);
    yudi_gpu_decode_rcg(0, 0, &rcg);
    assert(rcg.hw_clk_ctrl == 0);
}

static void test_smmu_specifiers_are_masked_smr_routes(void)
{
    static const uint32_t ids[YUDI_GPU_SMMU_ROLE_COUNT] = {0, 1, 2, 5};
    YudiGpuSmmuRoute route;
    unsigned role;

    for (role = 0; role < YUDI_GPU_SMMU_ROLE_COUNT; ++role) {
        assert(yudi_gpu_smmu_route(role, &route) == 0);
        assert(route.phandle == 0x221);
        assert(route.id == ids[role]);
        assert(route.mask == 0x400);
        assert(route.legacy_smr == (0x84000000u | ids[role]));
        assert(yudi_gpu_smmu_matches(&route, ids[role]));
        assert(yudi_gpu_smmu_matches(&route, ids[role] | 0x400));
        assert(!yudi_gpu_smmu_matches(&route, ids[role] ^ 1));
    }

    assert(yudi_gpu_smmu_decode(0x221, 7, 0x400, &route) == 0);
    assert(route.legacy_smr == 0x84000007u);
    assert(yudi_gpu_smmu_decode(0, 7, 0x400, &route) == -1);
    assert(yudi_gpu_smmu_decode(0x221, 0x10000, 0, &route) == -1);
    assert(yudi_gpu_smmu_decode(0x221, 0, 0x10000, &route) == -1);
    assert(yudi_gpu_smmu_route(YUDI_GPU_SMMU_ROLE_COUNT, &route) == -1);
}

static void test_smmu_smr_reuse_and_overlap_rules(void)
{
    YudiGpuSmmuRoute wide, narrow, other, partial;
    assert(yudi_gpu_smmu_decode(0x221, 0, 0x400, &wide) == 0);
    assert(yudi_gpu_smmu_decode(0x221, 0, 0, &narrow) == 0);
    assert(yudi_gpu_smmu_decode(0x221, 1, 0x400, &other) == 0);
    assert(yudi_gpu_smmu_decode(0x221, 0, 0x600, &partial) == 0);

    assert(yudi_gpu_smmu_smr_relation(&wide, &narrow) == YUDI_GPU_SMR_REUSE);
    assert(yudi_gpu_smmu_smr_relation(&narrow, &wide) == YUDI_GPU_SMR_CONFLICT);
    assert(yudi_gpu_smmu_smr_relation(&wide, &other) == YUDI_GPU_SMR_NEW_SLOT);
    assert(yudi_gpu_smmu_smr_relation(&wide, &partial) == YUDI_GPU_SMR_CONFLICT);
    assert(yudi_gpu_smmu_smr_relation(&wide, NULL) == YUDI_GPU_SMR_INVALID);
}

static void test_kgsl_word_translation_uses_physical_regions(void)
{
    uint64_t physical = 0;
    uint32_t offset = 0;

    /* gen7_reg.h values are dword indices from the KGSL GPU register base,
     * not byte offsets inside the GMU mapping. */
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GMU, 0x1f800,
                                      &physical, &offset) == 0);
    assert(physical == 0x03d7e000ull && offset == 0x16000u);
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GMU, 0x1f980,
                                      &physical, &offset) == 0);
    assert(physical == 0x03d7e600ull && offset == 0x16600u);

    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GPU, 0x3c45,
                                      &physical, &offset) == 0);
    assert(physical == 0x03d0f114ull && offset == 0x0f114u);

    /* A register must be decoded in the window that contains its physical
     * address; aliasing it through an arbitrary mapping is rejected. */
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GPU, 0x1f800,
                                      &physical, &offset) == -1);
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GMU, 0x3c45,
                                      &physical, &offset) == -1);
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_RSCC, 0x10,
                                      &physical, &offset) == -1);
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GMU, 0x40000,
                                      &physical, &offset) == -1);
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GMU, 0x1f800,
                                      NULL, &offset) == -1);
    assert(yudi_gpu_kgsl_word_address(YUDI_GPU_WINDOW_GMU, 0x1f800,
                                      &physical, NULL) == -1);
}

int main(void)
{
    test_stock_windows_and_simplified_subrange();
    test_gpucc_offsets_and_reset_indices();
    test_d1d23de3_gdsc_and_branch_values();
    test_smmu_specifiers_are_masked_smr_routes();
    test_smmu_smr_reuse_and_overlap_rules();
    test_kgsl_word_translation_uses_physical_regions();
    puts("PASS: yudi GPU profile windows, KGSL word translation, GPUCC/SMMU decode");
    return 0;
}
