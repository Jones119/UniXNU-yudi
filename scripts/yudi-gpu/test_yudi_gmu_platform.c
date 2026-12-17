/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gmu_audit.h"
#include "yudi_gmu_platform.h"

#include <stdio.h>

static int failures;
#define CHECK(x)                                                              \
    do {                                                                      \
        if (!(x)) {                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);               \
            ++failures;                                                       \
        }                                                                     \
    } while (0)

static void test_gmu_window_translation(void)
{
    uint32_t off = 0;

    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x1f800u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0x16000u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x1f81cu, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0x16070u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x1f82du, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0x160b4u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x1f980u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0x16600u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x1f985u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0x16614u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x23b11u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0x26c44u);

    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x19fffu, &off) ==
          YUDI_GMU_PLATFORM_BOUNDS);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x27c00u, &off) ==
          YUDI_GMU_PLATFORM_BOUNDS);
}

static void test_gpu_window_translation_and_invalid(void)
{
    uint32_t off = 0;

    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GPU, 0x3c45u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0xf114u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GPU, 0x3c46u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0xf118u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GPU, 0x10000u, &off) ==
          YUDI_GMU_PLATFORM_BOUNDS);

    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_CX_MISC, 0x39u, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0xe4u);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_CX_MISC, 0x3ffu, &off) ==
          YUDI_GMU_PLATFORM_OK);
    CHECK(off == 0xffcu);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_CX_MISC, 0x400u, &off) ==
          YUDI_GMU_PLATFORM_BOUNDS);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_CX_MISC, 0x4000u, &off) ==
          YUDI_GMU_PLATFORM_BOUNDS);

    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_QTBL_ADDR) == 1);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GPU,
          YUDI_GPU_GBIF_HALT) == 1);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_CX_MISC,
          YUDI_GPU_CX_MISC_TCM_RET_CNTL) == 1);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET) == 0);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_CTRL_INIT) == 0);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GPU,
          YUDI_GMU_CM3_SYSRESET) == 0);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_RSCC,
          YUDI_GMU_CM3_BOOT_CONFIG) == 0);

    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_RSCC, 0x1f800u, &off) ==
          YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_PDC, 0x1f800u, &off) ==
          YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU, 0x1f800u, NULL) ==
          YUDI_GMU_PLATFORM_INVALID);
}

static void test_stage31_write_gate(void)
{
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 0) == 1);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 1) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 2) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 0xffffffffu) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_CTRL_INIT, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_FW_INIT_RESULT, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_QTBL_ADDR, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GPU,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GPU,
          YUDI_GPU_GBIF_HALT, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_CX_MISC,
          YUDI_GPU_CX_MISC_TCM_RET_CNTL, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_RSCC,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_PDC,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_COUNT,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);

    /* The prepare gate keeps rejecting CM3 release and HFI INIT. */
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET) == 0);
    CHECK(yudi_gmu_platform_prepare_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_CTRL_INIT) == 0);
}

static void test_firmware_regions(void)
{
    CHECK(yudi_gmu_platform_classify(0x1000u, 0x1000u) ==
          YUDI_GMU_REGION_ITCM);
    CHECK(yudi_gmu_platform_classify(0x4000u, 0x1000u) ==
          YUDI_GMU_REGION_CACHE);
    CHECK(yudi_gmu_platform_classify(0x10004000u, 0x1000u) ==
          YUDI_GMU_REGION_DTCM);
    CHECK(yudi_gmu_platform_classify(0x60000000u, 0x1000u) ==
          YUDI_GMU_REGION_NONCACHED_KERNEL);
    CHECK(yudi_gmu_platform_classify(0xc0000000u, 0x1000u) ==
          YUDI_GMU_REGION_NONCACHED_EXTENDED);

    CHECK(yudi_gmu_platform_classify(0x2000u, 0x3000u) ==
          YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_classify(0x10000000u, 0x1000u) ==
          YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_classify(0xfffff000u, 0x2000u) ==
          YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_classify(0x4000u, 0u) ==
          YUDI_GMU_PLATFORM_INVALID);
}

static void test_hfi_iova_and_routes(void)
{
    const YudiGmuSmmuRoute *route;

    CHECK(yudi_gmu_platform_hfi_iova(0x60100000u) == YUDI_GMU_PLATFORM_OK);
    CHECK(yudi_gmu_platform_hfi_iova(0x60100800u) ==
          YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_hfi_iova(0u) == YUDI_GMU_PLATFORM_INVALID);
    CHECK(yudi_gmu_platform_hfi_iova(0xffffe000u) ==
          YUDI_GMU_PLATFORM_INVALID);

    CHECK(yudi_gmu_platform_route_count() == 4u);
    route = yudi_gmu_platform_route(3);
    CHECK(route && route->sid == 5u &&
          route->mask == YUDI_GMU_PLATFORM_SMMU_MASK);
    CHECK(yudi_gmu_platform_route(4) == NULL);
    CHECK(yudi_gmu_platform_route_valid(5u, 0x400u) == 1);
    CHECK(yudi_gmu_platform_route_valid(0u, 0x400u) == 1);
    CHECK(yudi_gmu_platform_route_valid(1u, 0x400u) == 1);
    CHECK(yudi_gmu_platform_route_valid(2u, 0x400u) == 1);
    CHECK(yudi_gmu_platform_route_valid(5u, 0u) == 0);
    CHECK(yudi_gmu_platform_route_valid(5u, 0x800u) == 0);
    CHECK(yudi_gmu_platform_route_valid(0x405u, 0x400u) == 0);
    CHECK(yudi_gmu_platform_route_valid(0x10005u, 0x400u) == 0);
}

static uint32_t fake_read(void *ctx, uint32_t offset)
{
    return *(uint32_t *)ctx + offset;
}

static void test_audit_table_and_dispatch(void)
{
    uint32_t gpucc_base = 0x1000u, gmu_base = 0x2000u, gpu_base = 0x3000u;
    YudiMmio gpucc;
    YudiMmio gmu;
    YudiMmio gpu;
    uint32_t value = 0;

    gpucc.read = fake_read;
    gpucc.write = NULL;
    gpucc.udelay = NULL;
    gpucc.ctx = &gpucc_base;
    gmu.read = fake_read;
    gmu.write = NULL;
    gmu.udelay = NULL;
    gmu.ctx = &gmu_base;
    gpu.read = fake_read;
    gpu.write = NULL;
    gpu.udelay = NULL;
    gpu.ctx = &gpu_base;

    CHECK(yudi_gmu_audit_count() == 26u);
    CHECK(yudi_gmu_audit_name(0) &&
          yudi_gmu_audit_window(0) == YUDI_GMU_AUDIT_GPUCC);
    CHECK(yudi_gmu_audit_offset(0) == 0x9108u);
    CHECK(yudi_gmu_audit_name(25) &&
          yudi_gmu_audit_window(25) == YUDI_GMU_AUDIT_GPU);
    CHECK(yudi_gmu_audit_offset(25) == 0x3c46u);
    CHECK(yudi_gmu_audit_name(26) == NULL);

    for (unsigned i = 0; i < yudi_gmu_audit_count(); ++i) {
        uint32_t expected;
        if (yudi_gmu_audit_window(i) == YUDI_GMU_AUDIT_GPUCC) {
            expected = gpucc_base + yudi_gmu_audit_offset(i);
        } else if (yudi_gmu_audit_window(i) == YUDI_GMU_AUDIT_GMU) {
            uint32_t off = 0;
            CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                               yudi_gmu_audit_offset(i),
                                               &off) == YUDI_GMU_PLATFORM_OK);
            expected = gmu_base + off;
        } else {
            uint32_t off = 0;
            CHECK(yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GPU,
                                               yudi_gmu_audit_offset(i),
                                               &off) == YUDI_GMU_PLATFORM_OK);
            expected = gpu_base + off;
        }
        CHECK(yudi_gmu_audit_read(i, &gpucc, &gmu, &gpu, &value) == 0);
        CHECK(value == expected);
    }

    CHECK(yudi_gmu_audit_read(26, &gpucc, &gmu, &gpu, &value) == -1);
    CHECK(yudi_gmu_audit_read(0, &gpucc, &gmu, &gpu, NULL) == -1);
    CHECK(yudi_gmu_audit_read(0, NULL, &gmu, &gpu, &value) == -1);
    CHECK(yudi_gmu_audit_read(12, &gpucc, NULL, &gpu, &value) == -1);
    CHECK(yudi_gmu_audit_read(24, &gpucc, &gmu, NULL, &value) == -1);
}

int main(void)
{
    test_gmu_window_translation();
    test_gpu_window_translation_and_invalid();
    test_stage31_write_gate();
    test_firmware_regions();
    test_hfi_iova_and_routes();
    test_audit_table_and_dispatch();
    if (failures) {
        printf("FAIL: yudi gmu platform (%d checks)\n", failures);
        return 1;
    }
    printf("PASS: yudi gmu platform\n");
    return 0;
}
