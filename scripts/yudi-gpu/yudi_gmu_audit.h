/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 17 read-only GMU/HFI preflight table.
 *
 * Every entry is a read-only observation. The GPUCC entries use full-window
 * byte offsets; the GMU and GPU entries use KGSL dword offsets and are
 * translated through yudi_gmu_platform_reg_offset(). No write callback is
 * referenced.
 */
#ifndef YUDI_GMU_AUDIT_H
#define YUDI_GMU_AUDIT_H

#include <stdint.h>

#include "yudi_cx_power.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    YUDI_GMU_AUDIT_GPUCC = 0,
    YUDI_GMU_AUDIT_GMU,
    YUDI_GMU_AUDIT_GPU,
    YUDI_GMU_AUDIT_WINDOW_COUNT
} YudiGmuAuditWindow;

unsigned yudi_gmu_audit_count(void);
const char *yudi_gmu_audit_name(unsigned index);
unsigned yudi_gmu_audit_window(unsigned index);
/* GPUCC: byte offset. GMU/GPU: KGSL dword offset. */
uint32_t yudi_gmu_audit_offset(unsigned index);

/* Read one entry through the matching read-only window. Returns 0, or -1 for
 * an invalid index/pointer/read callback or a translation failure. */
int yudi_gmu_audit_read(unsigned index, const YudiMmio *gpucc,
                        const YudiMmio *gmu, const YudiMmio *gpu,
                        uint32_t *value);

#ifdef __cplusplus
}
#endif
#endif
