/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_gmu_prereq.h"

#include <stddef.h>

/* PDC: GEN7_PDC_GPU_* are dword indices in the 0xb290000 resource.
 * RSC: GEN7_RSCC_* are dword indices in the GPU's independent 0x3d50000
 * resource. AO-named GMU controls here still use the main GMU KGSL region:
 * global dword 0x23b07 translates by (n - 0x1a000) * 4. The separate
 * 0x3d40000 gmu_ao_blk_dec0 region has global dwords 0x10000..0x13fff. */
typedef struct {
    const char *name;
    unsigned window;
    uint32_t offset;
} Entry;

#define PDC_REG(dword) ((dword) * 4u)
#define RSC_REG(dword) ((dword) * 4u)
#define AO_REG(dword) (((dword) - 0x1a000u) * 4u)

static const Entry kEntries[YUDI_GMU_PREREQ_MAX_ENTRIES] = {
    {"pdc_seq_start", YUDI_GMU_PREREQ_WINDOW_PDC, PDC_REG(0x1148u)},
    {"pdc_enable", YUDI_GMU_PREREQ_WINDOW_PDC, PDC_REG(0x1140u)},

    {"rsc_status0", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00004u)},
    {"rsc_pdc_seq_start", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00008u)},
    {"rsc_pdc_match_lo", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00009u)},
    {"rsc_pdc_match_hi", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0000au)},
    {"rsc_pdc_slave_id", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0000bu)},
    {"rsc_hidden_cmd0_addr", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0000du)},
    {"rsc_hidden_cmd0_data", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0000eu)},
    {"rsc_hidden_cmd1_addr", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0000fu)},
    {"rsc_hidden_cmd1_data", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00010u)},
    {"rsc_hidden_cmd2_addr", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00011u)},
    {"rsc_hidden_cmd2_data", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00012u)},
    {"rsc_override_start", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00100u)},
    {"rsc_seq_busy", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00101u)},
    {"rsc_seq_mem0", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00180u)},
    {"rsc_seq_mem4", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00181u)},
    {"rsc_seq_mem8", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00182u)},
    {"rsc_seq_mem12", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00183u)},
    {"rsc_seq_mem16", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00184u)},
    {"rsc_tcs0_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00346u)},
    {"rsc_tcs1_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x003eeu)},
    {"rsc_tcs2_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00496u)},
    {"rsc_tcs3_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0053eu)},
    {"rsc_tcs4_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x005e6u)},
    {"rsc_tcs5_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0068eu)},
    {"rsc_tcs6_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00736u)},
    {"rsc_tcs7_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x007deu)},
    {"rsc_tcs8_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x00886u)},
    {"rsc_tcs9_status", YUDI_GMU_PREREQ_WINDOW_RSCC, RSC_REG(0x0092eu)},

    {"gmu_rscc_control_req", YUDI_GMU_PREREQ_WINDOW_GMU_AO,
     AO_REG(0x23b07u)},
    {"gmu_rscc_control_ack", YUDI_GMU_PREREQ_WINDOW_GMU_AO,
     AO_REG(0x23b08u)},
    {"gmu_ao_spare_cntl", YUDI_GMU_PREREQ_WINDOW_GMU_AO,
     AO_REG(0x23b16u)},
};

enum {
    ENTRY_PDC_SEQ_START = 0,
    ENTRY_PDC_ENABLE = 1,
    ENTRY_RSC_STATUS0 = 2,
    ENTRY_RSC_PDC_SEQ_START = 3,
    ENTRY_RSC_PDC_MATCH_LO = 4,
    ENTRY_RSC_PDC_MATCH_HI = 5,
    ENTRY_RSC_PDC_SLAVE_ID = 6,
    ENTRY_RSC_HIDDEN_CMD0_ADDR = 7,
    ENTRY_RSC_HIDDEN_CMD0_DATA = 8,
    ENTRY_RSC_HIDDEN_CMD1_ADDR = 9,
    ENTRY_RSC_HIDDEN_CMD1_DATA = 10,
    ENTRY_RSC_HIDDEN_CMD2_ADDR = 11,
    ENTRY_RSC_HIDDEN_CMD2_DATA = 12,
    ENTRY_RSC_OVERRIDE_START = 13,
    ENTRY_RSC_SEQ_MEM0 = 15,
};

static uint64_t bit(unsigned index)
{
    return UINT64_C(1) << index;
}

static int value_if_valid(const YudiGmuPrereqResult *result, unsigned index,
                          uint32_t *value)
{
    if (!(result->valid_mask & bit(index))) return -1;
    *value = result->values[index];
    return 0;
}

unsigned yudi_gmu_prereq_count(void)
{
    return YUDI_GMU_PREREQ_MAX_ENTRIES;
}

const char *yudi_gmu_prereq_name(unsigned index)
{
    return index < YUDI_GMU_PREREQ_MAX_ENTRIES ? kEntries[index].name : NULL;
}

unsigned yudi_gmu_prereq_window(unsigned index)
{
    return index < YUDI_GMU_PREREQ_MAX_ENTRIES
               ? kEntries[index].window
               : YUDI_GMU_PREREQ_WINDOW_COUNT;
}

uint64_t yudi_gmu_prereq_window_base(unsigned window)
{
    if (window == YUDI_GMU_PREREQ_WINDOW_PDC) return 0x0b290000ull;
    if (window == YUDI_GMU_PREREQ_WINDOW_RSCC) return 0x03d50000ull;
    if (window == YUDI_GMU_PREREQ_WINDOW_GMU_AO) return 0x03d68000ull;
    return 0;
}

uint32_t yudi_gmu_prereq_window_size(unsigned window)
{
    if (window == YUDI_GMU_PREREQ_WINDOW_PDC ||
        window == YUDI_GMU_PREREQ_WINDOW_RSCC)
        return 0x10000u;
    if (window == YUDI_GMU_PREREQ_WINDOW_GMU_AO) return 0x37000u;
    return 0;
}

uint32_t yudi_gmu_prereq_offset(unsigned index)
{
    return index < YUDI_GMU_PREREQ_MAX_ENTRIES ? kEntries[index].offset : 0u;
}

int yudi_gmu_prereq_run(const YudiGmuPrereqIo *io,
                        YudiGmuPrereqResult *result)
{
    static const unsigned config_indices[] = {
        ENTRY_RSC_STATUS0, ENTRY_RSC_PDC_SLAVE_ID,
        ENTRY_RSC_HIDDEN_CMD0_DATA, ENTRY_RSC_HIDDEN_CMD0_ADDR,
        ENTRY_RSC_HIDDEN_CMD1_DATA, ENTRY_RSC_HIDDEN_CMD1_ADDR,
        ENTRY_RSC_HIDDEN_CMD2_DATA, ENTRY_RSC_HIDDEN_CMD2_ADDR,
        ENTRY_RSC_OVERRIDE_START, ENTRY_RSC_PDC_SEQ_START,
        ENTRY_RSC_PDC_MATCH_LO, ENTRY_RSC_PDC_MATCH_HI,
    };
    static const uint32_t config_values[] = {
        UINT32_C(0x01000000), 1,
        0, 0,
        0, 0,
        UINT32_C(0x80000000), 0,
        0, 0x4520, 0x4510, 0x4514,
    };
    static const unsigned ucode_indices[] = {
        ENTRY_RSC_SEQ_MEM0, ENTRY_RSC_SEQ_MEM0 + 1,
        ENTRY_RSC_SEQ_MEM0 + 2, ENTRY_RSC_SEQ_MEM0 + 3,
        ENTRY_RSC_SEQ_MEM0 + 4,
    };
    static const uint32_t ucode_values[] = {
        UINT32_C(0xeaaae5a0), UINT32_C(0xe1a1ebab),
        UINT32_C(0xa2e0a581), UINT32_C(0xecac82e2),
        UINT32_C(0x0020edad),
    };
    uint32_t value = 0;
    int all_read = 1;

    if (!io || !io->read32 || !result) return -1;
    *result = (YudiGmuPrereqResult){0};
    for (unsigned i = 0; i < YUDI_GMU_PREREQ_MAX_ENTRIES; ++i) {
        int rc = io->read32(io->cookie, i, kEntries[i].window,
                            kEntries[i].offset, &value);
        ++result->reads;
        if (rc) {
            ++result->failures;
            result->failed_mask |= bit(i);
            all_read = 0;
            continue;
        }
        result->values[i] = value;
        result->valid_mask |= bit((int)i);
    }
    result->complete = (unsigned)all_read;

    if (!value_if_valid(result, ENTRY_PDC_SEQ_START, &value) && value == 0 &&
        !value_if_valid(result, ENTRY_PDC_ENABLE, &value) &&
        value == UINT32_C(0x80000001))
        result->pdc_stock_match = 1;

    result->rsc_config_match = 1;
    for (unsigned i = 0; i < sizeof(config_indices) / sizeof(config_indices[0]);
         ++i) {
        if (value_if_valid(result, config_indices[i], &value) ||
            (config_indices[i] == ENTRY_RSC_STATUS0
                 ? ((value & UINT32_C(0x01000000)) != config_values[i])
                 : value != config_values[i])) {
            result->rsc_config_match = 0;
            break;
        }
    }

    result->rsc_ucode_match = 1;
    for (unsigned i = 0; i < sizeof(ucode_indices) / sizeof(ucode_indices[0]);
         ++i) {
        if (value_if_valid(result, ucode_indices[i], &value) ||
            value != ucode_values[i]) {
            result->rsc_ucode_match = 0;
            break;
        }
    }

    /* This module has no AOP mailbox or ICC provider and deliberately cannot
     * declare CM3/HFI readiness. PDC/RSC are loaded after CM3 release by stock. */
    result->ready_for_cm3 = 0;
    result->ready_for_hfi = 0;
    result->direct_aop_mailbox_accessed = 0;
    result->icc_voted = 0;
    return all_read ? 0 : -1;
}
