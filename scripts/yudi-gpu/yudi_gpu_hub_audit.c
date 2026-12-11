#include "yudi_gpu_hub_audit.h"

#include <stddef.h>

typedef struct {
    const char *name;
    YudiHubAuditWindow window;
    uint32_t offset;
} AuditEntry;

/* Order groups resets, then CX/hub branches, then RCGs/dividers, then votes. */
static const AuditEntry kAudit[] = {
    {"xo_bcr", YUDI_HUB_AUDIT_GPUCC, 0x9000u},
    {"gx_bcr", YUDI_HUB_AUDIT_GPUCC, 0x9058u},
    {"cx_bcr", YUDI_HUB_AUDIT_GPUCC, 0x9104u},
    {"gfx3d_aon_bcr", YUDI_HUB_AUDIT_GPUCC, 0x9198u},
    {"gmu_bcr", YUDI_HUB_AUDIT_GPUCC, 0x9314u},
    {"fast_hub_bcr", YUDI_HUB_AUDIT_GPUCC, 0x93e4u},
    {"ff_bcr", YUDI_HUB_AUDIT_GPUCC, 0x9470u},

    {"cx_gdscr", YUDI_HUB_AUDIT_GPUCC, 0x9108u},
    {"cx_hw_ctrl", YUDI_HUB_AUDIT_GPUCC, 0x910cu},

    {"ahb_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x911cu},
    {"crc_ahb_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x9120u},
    {"cx_apb_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x912cu},
    {"cx_gmu_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x913cu},
    {"hub_cx_int_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x9148u},
    {"hub_aon_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x93e8u},
    {"memnoc_gfx_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x9150u},
    {"cxo_aon_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x9004u},
    {"freq_measure_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x9008u},
    {"demet_cbcr", YUDI_HUB_AUDIT_GPUCC, 0x900cu},

    {"xo_rcg_cmd", YUDI_HUB_AUDIT_GPUCC, 0x9010u},
    {"xo_rcg_cfg", YUDI_HUB_AUDIT_GPUCC, 0x9014u},
    {"hub_rcg_cmd", YUDI_HUB_AUDIT_GPUCC, 0x93ecu},
    {"hub_rcg_cfg", YUDI_HUB_AUDIT_GPUCC, 0x93f0u},
    {"hub_cx_div", YUDI_HUB_AUDIT_GPUCC, 0x942cu},
    {"hub_ahb_div", YUDI_HUB_AUDIT_GPUCC, 0x9430u},
    {"hlos1_vote", YUDI_HUB_AUDIT_GPUCC, 0x7000u},

    {"gpll0_vote", YUDI_HUB_AUDIT_GCC, 0x62018u},
    {"gpu_gpll0_branches", YUDI_HUB_AUDIT_GCC, 0x62000u},
};

unsigned yudi_gpu_hub_audit_count(void)
{
    return sizeof(kAudit) / sizeof(kAudit[0]);
}

const char *yudi_gpu_hub_audit_name(unsigned index)
{
    return index < yudi_gpu_hub_audit_count() ? kAudit[index].name : NULL;
}

YudiHubAuditWindow yudi_gpu_hub_audit_window(unsigned index)
{
    return index < yudi_gpu_hub_audit_count() ? kAudit[index].window
                                              : YUDI_HUB_AUDIT_GPUCC;
}

uint32_t yudi_gpu_hub_audit_offset(unsigned index)
{
    return index < yudi_gpu_hub_audit_count() ? kAudit[index].offset : 0u;
}

int yudi_gpu_hub_audit_read(unsigned index, const YudiMmio *gpucc,
                            const YudiMmio *gcc, uint32_t *value)
{
    if (!gpucc || !gcc || !value || index >= yudi_gpu_hub_audit_count())
        return YUDI_HUB_AUDIT_INVALID;
    if (!gpucc->read || !gcc->read)
        return YUDI_HUB_AUDIT_INVALID;

    const AuditEntry *entry = &kAudit[index];
    const YudiMmio *io = entry->window == YUDI_HUB_AUDIT_GPUCC ? gpucc : gcc;
    *value = io->read(io->ctx, entry->offset);
    return YUDI_HUB_AUDIT_OK;
}
