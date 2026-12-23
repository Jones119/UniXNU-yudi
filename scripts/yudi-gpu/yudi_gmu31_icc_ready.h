/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 ICC_RELEASE owner readiness producer (freestanding, host-testable). */
#ifndef YUDI_GMU31_ICC_READY_H
#define YUDI_GMU31_ICC_READY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_ICC_READY_VERSION 1u
#define YUDI_GMU31_ICC_BCM_ALL_MASK 0x0fu /* SH0 | MC0 | ACV | CN0 */

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t cmd_db_loaded;
    uint32_t bcm_mask;
    uint32_t release_committed;
    uint32_t lease_active;
    int32_t last_error;
} YudiGmu31IccReadyFacts;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t fail_mask;
    uint32_t report;
} YudiGmu31IccReadyResult;

enum {
    YUDI_GMU31_ICC_FAIL_CMD_DB = 1u << 0,
    YUDI_GMU31_ICC_FAIL_BCM = 1u << 1,
    YUDI_GMU31_ICC_FAIL_COMMIT = 1u << 2,
    YUDI_GMU31_ICC_FAIL_LEASE = 1u << 3,
    YUDI_GMU31_ICC_FAIL_ERROR = 1u << 4,
};

int yudi_gmu31_icc_ready_eval(const YudiGmu31IccReadyFacts *facts,
                              YudiGmu31IccReadyResult *out);
int yudi_gmu31_icc_ready_should_report(const YudiGmu31IccReadyResult *result);
int yudi_gmu31_icc_ready_submit(const YudiGmu31IccReadyFacts *facts,
                                YudiGmu31IccReadyResult *out);

#ifdef __cplusplus
}
#endif
#endif
