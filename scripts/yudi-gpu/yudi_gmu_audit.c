#include "yudi_gmu_audit.h"

#include <stddef.h>

#include "yudi_gmu_platform.h"

typedef struct {
    const char *name;
    unsigned window;
    uint32_t offset;
} AuditEntry;

static const AuditEntry kAudit[] = {
    /* GPUCC, full-window byte offsets. */
    {"cx_gdscr", YUDI_GMU_AUDIT_GPUCC, 0x9108u},
    {"cx_hw_ctrl", YUDI_GMU_AUDIT_GPUCC, 0x910cu},
    {"cx_gmu", YUDI_GMU_AUDIT_GPUCC, 0x913cu},
    {"gx_gmu", YUDI_GMU_AUDIT_GPUCC, 0x90bcu},
    {"gmu_rcg_cmd", YUDI_GMU_AUDIT_GPUCC, 0x9318u},
    {"gmu_rcg_cfg", YUDI_GMU_AUDIT_GPUCC, 0x931cu},
    {"xo_rcg_cmd", YUDI_GMU_AUDIT_GPUCC, 0x9010u},
    {"xo_rcg_cfg", YUDI_GMU_AUDIT_GPUCC, 0x9014u},
    {"hub_rcg_cmd", YUDI_GMU_AUDIT_GPUCC, 0x93ecu},
    {"hub_rcg_cfg", YUDI_GMU_AUDIT_GPUCC, 0x93f0u},
    {"ahb", YUDI_GMU_AUDIT_GPUCC, 0x911cu},
    {"memnoc_gfx", YUDI_GMU_AUDIT_GPUCC, 0x9150u},
    /* GMU window, KGSL dwords (translated by dword*4-0x68000). */
    {"cm3_sysreset", YUDI_GMU_AUDIT_GMU, YUDI_GMU_CM3_SYSRESET},
    {"cm3_boot_config", YUDI_GMU_AUDIT_GMU, YUDI_GMU_CM3_BOOT_CONFIG},
    {"cm3_fw_init", YUDI_GMU_AUDIT_GMU, YUDI_GMU_CM3_FW_INIT_RESULT},
    {"cm3_cfg", YUDI_GMU_AUDIT_GMU, YUDI_GMU_CM3_CFG},
    {"hfi_ctrl_status", YUDI_GMU_AUDIT_GMU, YUDI_GMU_HFI_CTRL_STATUS},
    {"hfi_qtbl_info", YUDI_GMU_AUDIT_GMU, YUDI_GMU_HFI_QTBL_INFO},
    {"hfi_qtbl_addr", YUDI_GMU_AUDIT_GMU, YUDI_GMU_HFI_QTBL_ADDR},
    {"hfi_ctrl_init", YUDI_GMU_AUDIT_GMU, YUDI_GMU_HFI_CTRL_INIT},
    {"icache_cfg", YUDI_GMU_AUDIT_GMU, YUDI_GMU_ICACHE_CONFIG},
    {"dcache_cfg", YUDI_GMU_AUDIT_GMU, YUDI_GMU_DCACHE_CONFIG},
    {"sys_bus_cfg", YUDI_GMU_AUDIT_GMU, YUDI_GMU_SYS_BUS_CONFIG},
    {"ahb_fence_range0", YUDI_GMU_AUDIT_GMU, YUDI_GMU_AHB_FENCE_RANGE_0},
    /* GPU window, KGSL dwords (translated by dword*4). */
    {"gbif_halt", YUDI_GMU_AUDIT_GPU, 0x3c45u},
    {"gbif_halt_ack", YUDI_GMU_AUDIT_GPU, 0x3c46u},
};

unsigned yudi_gmu_audit_count(void)
{
    return sizeof(kAudit) / sizeof(kAudit[0]);
}

const char *yudi_gmu_audit_name(unsigned index)
{
    return index < yudi_gmu_audit_count() ? kAudit[index].name : NULL;
}

unsigned yudi_gmu_audit_window(unsigned index)
{
    return index < yudi_gmu_audit_count() ? kAudit[index].window
                                          : YUDI_GMU_AUDIT_WINDOW_COUNT;
}

uint32_t yudi_gmu_audit_offset(unsigned index)
{
    return index < yudi_gmu_audit_count() ? kAudit[index].offset : 0u;
}

static int read_window(const YudiMmio *io, uint32_t offset, uint32_t *value)
{
    if (!io || !io->read || !value)
        return -1;
    *value = io->read(io->ctx, offset);
    return 0;
}

int yudi_gmu_audit_read(unsigned index, const YudiMmio *gpucc,
                        const YudiMmio *gmu, const YudiMmio *gpu,
                        uint32_t *value)
{
    uint32_t offset;
    int rc;

    if (index >= yudi_gmu_audit_count() || !value)
        return -1;
    switch (kAudit[index].window) {
    case YUDI_GMU_AUDIT_GPUCC:
        return read_window(gpucc, kAudit[index].offset, value);
    case YUDI_GMU_AUDIT_GMU:
        rc = yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                          kAudit[index].offset, &offset);
        return rc ? rc : read_window(gmu, offset, value);
    case YUDI_GMU_AUDIT_GPU:
        rc = yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GPU,
                                          kAudit[index].offset, &offset);
        return rc ? rc : read_window(gpu, offset, value);
    default:
        return -1;
    }
}
