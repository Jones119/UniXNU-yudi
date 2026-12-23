/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 GMU_PREPARE owner readiness producer (freestanding, host-testable). */
#ifndef YUDI_GMU31_PREPARE_READY_H
#define YUDI_GMU31_PREPARE_READY_H

#include <stdint.h>

#include "yudi_gmu31_ready.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_PREPARE_READY_VERSION 1u
#define YUDI_GMU31_PREPARE_PREREQ_MASK                                         \
    (YUDI_GMU31_READY_ICC_RELEASE | YUDI_GMU31_READY_RPMH |                    \
     YUDI_GMU31_READY_CLOCK | YUDI_GMU31_READY_POWER | YUDI_GMU31_READY_SMMU)

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t prereq_mask;
    uint32_t firmware_verified;
    uint32_t hfi_tables_built;
    uint32_t cm3_released;
    uint32_t hfi_started;
    int32_t last_error;
} YudiGmu31PrepareReadyFacts;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t fail_mask;
    uint32_t report;
} YudiGmu31PrepareReadyResult;

enum {
    YUDI_GMU31_PREPARE_FAIL_PREREQ = 1u << 0,
    YUDI_GMU31_PREPARE_FAIL_FIRMWARE = 1u << 1,
    YUDI_GMU31_PREPARE_FAIL_HFI_TABLES = 1u << 2,
    YUDI_GMU31_PREPARE_FAIL_CM3 = 1u << 3,
    YUDI_GMU31_PREPARE_FAIL_HFI_START = 1u << 4,
    YUDI_GMU31_PREPARE_FAIL_ERROR = 1u << 5,
};

int yudi_gmu31_prepare_ready_eval(const YudiGmu31PrepareReadyFacts *facts,
                                  YudiGmu31PrepareReadyResult *out);
int yudi_gmu31_prepare_ready_should_report(
    const YudiGmu31PrepareReadyResult *result);
int yudi_gmu31_prepare_ready_submit(const YudiGmu31PrepareReadyFacts *facts,
                                    YudiGmu31PrepareReadyResult *out);

#ifdef __cplusplus
}
#endif
#endif
