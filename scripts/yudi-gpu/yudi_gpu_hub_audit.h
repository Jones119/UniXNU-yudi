/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef YUDI_GPU_HUB_AUDIT_H
#define YUDI_GPU_HUB_AUDIT_H

#include <stdint.h>
#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Read-only audit of the GPUCC hub/AHB path after stage12 showed that a
 * running 150 MHz hub_ahb_div parent is not enough for gpu_cc_ahb_clk 0x911c
 * bit0 to hold.
 *
 * Sources (pinned yudi kernel 202c7eaa):
 *   gpucc-waipio.c qcom_reset_map: XO 0x9000, GX 0x9058, CX 0x9104,
 *     GFX3D_AON 0x9198, GMU 0x9314, FAST_HUB 0x93e4, FF 0x9470, ACD 0x9358
 *   branch CBCRs 0x911c/0x9120/0x912c/0x913c/0x9148/0x93e8/0x9150/0x9004/
 *     0x9008/0x900c, GDSCR 0x9108, HW_CTRL 0x910c
 *   hub RCG 0x93ec/0x93f0, dividers 0x942c/0x9430, XO RCG 0x9010/0x9014
 *   HLOS1 SMMU vote 0x7000
 *   GCC GPLL0 vote 0x62018 and gpu GPLL0 branches 0x62000
 *
 * No entry is written, and the probe maps both windows read-only. Values are
 * evidence only: a zero BCR does not prove a reset is released, and a CBCR
 * read does not prove gate ownership.
 */

typedef enum {
    YUDI_HUB_AUDIT_GPUCC = 0,
    YUDI_HUB_AUDIT_GCC = 1
} YudiHubAuditWindow;

unsigned yudi_gpu_hub_audit_count(void);
const char *yudi_gpu_hub_audit_name(unsigned index);
YudiHubAuditWindow yudi_gpu_hub_audit_window(unsigned index);
uint32_t yudi_gpu_hub_audit_offset(unsigned index);

#define YUDI_HUB_AUDIT_OK 0
#define YUDI_HUB_AUDIT_INVALID (-22)

/* Read one audited register. Only the read callback of the matching window is
 * used; a missing callback or out-of-range index returns INVALID. */
int yudi_gpu_hub_audit_read(unsigned index, const YudiMmio *gpucc,
                            const YudiMmio *gcc, uint32_t *value);

#ifdef __cplusplus
}
#endif
#endif
