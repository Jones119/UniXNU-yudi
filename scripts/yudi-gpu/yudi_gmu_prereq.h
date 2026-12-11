/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage24 read-only GPU PDC/RSC/AO observations.
 *
 * Register offsets in this module are absolute byte offsets inside each
 * 64 KiB resource, except GMU_AO which stays inside the 0x37000-byte GMU
 * window. They are not KGSL dword numbers.
 *
 * The stock sequence releases CM3 before loading PDC/RSC. Consequently an
 * unloaded signature here is not evidence that CM3 release is impossible.
 * These observations never establish CM3, HFI, ICC, AOP or runtime readiness.
 */
#ifndef YUDI_GMU_PREREQ_H
#define YUDI_GMU_PREREQ_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU_PREREQ_MAX_ENTRIES 33u

typedef enum {
    YUDI_GMU_PREREQ_WINDOW_PDC = 0,
    YUDI_GMU_PREREQ_WINDOW_RSCC,
    YUDI_GMU_PREREQ_WINDOW_GMU_AO,
    YUDI_GMU_PREREQ_WINDOW_COUNT
} YudiGmuPrereqWindow;

typedef struct {
    void *cookie;
    int (*read32)(void *cookie, unsigned index, unsigned window,
                  uint32_t offset, uint32_t *value);
} YudiGmuPrereqIo;

typedef struct {
    uint32_t values[YUDI_GMU_PREREQ_MAX_ENTRIES];
    uint64_t valid_mask;
    uint64_t failed_mask;
    unsigned reads;
    unsigned failures;
    unsigned complete;
    unsigned pdc_stock_match;
    unsigned rsc_config_match;
    unsigned rsc_ucode_match;
    unsigned ready_for_cm3;
    unsigned ready_for_hfi;
    unsigned direct_aop_mailbox_accessed;
    unsigned icc_voted;
} YudiGmuPrereqResult;

unsigned yudi_gmu_prereq_count(void);
const char *yudi_gmu_prereq_name(unsigned index);
unsigned yudi_gmu_prereq_window(unsigned index);
uint64_t yudi_gmu_prereq_window_base(unsigned window);
uint32_t yudi_gmu_prereq_window_size(unsigned window);
uint32_t yudi_gmu_prereq_offset(unsigned index);

/* Read the complete fixed table, continuing after failures. Returns 0 only
 * when every entry was read. Match flags require all constituent reads and
 * exact stock values (or the status0 bit24 setting); they remain observations
 * only and never set either readiness flag. */
int yudi_gmu_prereq_run(const YudiGmuPrereqIo *, YudiGmuPrereqResult *);

#ifdef __cplusplus
}
#endif
#endif
