#include "yudi_gmu_platform.h"

#include <stddef.h>

typedef struct {
    uint32_t start;
    uint32_t size;
    int region;
} FirmwareRegion;

static const FirmwareRegion kRegions[] = {
    {0x00000000u, 0x00004000u, YUDI_GMU_REGION_ITCM},
    {0x00004000u, 0x00ffc000u, YUDI_GMU_REGION_CACHE},
    {0x10004000u, 0x00004000u, YUDI_GMU_REGION_DTCM},
    {0x60000000u, 0x20000000u, YUDI_GMU_REGION_NONCACHED_KERNEL},
    {0xc0000000u, 0x20000000u, YUDI_GMU_REGION_NONCACHED_EXTENDED},
};

static const YudiGmuSmmuRoute kRoutes[YUDI_GMU_PLATFORM_SMMU_ROUTE_COUNT] = {
    {0u, YUDI_GMU_PLATFORM_SMMU_MASK, "user"},
    {1u, YUDI_GMU_PLATFORM_SMMU_MASK, "lpac"},
    {2u, YUDI_GMU_PLATFORM_SMMU_MASK, "secure"},
    {5u, YUDI_GMU_PLATFORM_SMMU_MASK, "gmu"},
};

int yudi_gmu_platform_reg_offset(unsigned window, uint32_t dword,
                                 uint32_t *offset)
{
    uint64_t byte;

    if (!offset)
        return YUDI_GMU_PLATFORM_INVALID;
    byte = (uint64_t)dword * 4ull;
    if (window == YUDI_GMU_WINDOW_GMU) {
        if (byte < YUDI_GMU_PLATFORM_GMU_BIAS)
            return YUDI_GMU_PLATFORM_BOUNDS;
        byte -= YUDI_GMU_PLATFORM_GMU_BIAS;
        if (byte >= YUDI_GMU_PLATFORM_GMU_SIZE)
            return YUDI_GMU_PLATFORM_BOUNDS;
    } else if (window == YUDI_GMU_WINDOW_GPU) {
        if (byte >= YUDI_GMU_PLATFORM_GPU_SIZE)
            return YUDI_GMU_PLATFORM_BOUNDS;
    } else if (window == YUDI_GMU_WINDOW_CX_MISC) {
        /* Independent 0x3d9e000+0x1000 resource, distinct from RSCC. */
        if (byte >= 0x1000ull)
            return YUDI_GMU_PLATFORM_BOUNDS;
    } else {
        return YUDI_GMU_PLATFORM_INVALID;
    }
    *offset = (uint32_t)byte;
    return YUDI_GMU_PLATFORM_OK;
}

int yudi_gmu_platform_prepare_write_allowed(unsigned window, uint32_t reg)
{
    if (window == YUDI_GMU_WINDOW_GPU)
        return reg == YUDI_GPU_GBIF_HALT;
    if (window == YUDI_GMU_WINDOW_CX_MISC)
        return reg == YUDI_GPU_CX_MISC_TCM_RET_CNTL;
    if (window != YUDI_GMU_WINDOW_GMU) return 0;
    switch (reg) {
    case YUDI_GMU_CM3_FALNEXT_INTF:
    case YUDI_GMU_CM3_FAL_INTF:
    case YUDI_GMU_CM3_FW_INIT_RESULT:
    case YUDI_GMU_CM3_BOOT_CONFIG:
    case YUDI_GMU_HFI_QTBL_ADDR:
    case YUDI_GMU_HFI_QTBL_INFO:
    case YUDI_GMU_AHB_FENCE_RANGE_0:
    case YUDI_GMU_CM3_CFG:
    case YUDI_GMU_GENERAL_8:
    case YUDI_GMU_GENERAL_9:
    case YUDI_GMU_GENERAL_10:
    case YUDI_GMU_SYS_BUS_CONFIG:
    case YUDI_GMU_ICACHE_CONFIG:
    case YUDI_GMU_DCACHE_CONFIG:
        return reg != YUDI_GMU_CM3_SYSRESET &&
               reg != YUDI_GMU_HFI_CTRL_INIT;
    default:
        return 0;
    }
}

int yudi_gmu_platform_stage31_write_allowed(unsigned window, uint32_t reg,
                                            uint32_t value)
{
    return window == YUDI_GMU_WINDOW_GMU && reg == YUDI_GMU_CM3_SYSRESET &&
           value == 0;
}

int yudi_gmu_platform_classify(uint32_t address, uint32_t bytes)
{
    uint64_t end;

    if (!bytes)
        return YUDI_GMU_PLATFORM_INVALID;
    end = (uint64_t)address + bytes;
    for (unsigned i = 0; i < sizeof(kRegions) / sizeof(kRegions[0]); ++i) {
        const uint64_t region_end =
            (uint64_t)kRegions[i].start + kRegions[i].size;
        if (address >= kRegions[i].start && end <= region_end)
            return kRegions[i].region;
    }
    return YUDI_GMU_PLATFORM_INVALID;
}

int yudi_gmu_platform_hfi_iova(uint64_t iova)
{
    if (!iova || (iova & 0xfffull))
        return YUDI_GMU_PLATFORM_INVALID;
    if (iova + YUDI_GMU_PLATFORM_HFI_BYTES > 0x100000000ull)
        return YUDI_GMU_PLATFORM_INVALID;
    return YUDI_GMU_PLATFORM_OK;
}

unsigned yudi_gmu_platform_route_count(void)
{
    return YUDI_GMU_PLATFORM_SMMU_ROUTE_COUNT;
}

const YudiGmuSmmuRoute *yudi_gmu_platform_route(unsigned index)
{
    return index < YUDI_GMU_PLATFORM_SMMU_ROUTE_COUNT ? &kRoutes[index]
                                                      : NULL;
}

int yudi_gmu_platform_route_valid(unsigned sid, unsigned mask)
{
    if (mask != YUDI_GMU_PLATFORM_SMMU_MASK)
        return 0;
    if (sid & mask)
        return 0;
    if ((sid | mask) > 0xffffu)
        return 0;
    return 1;
}
