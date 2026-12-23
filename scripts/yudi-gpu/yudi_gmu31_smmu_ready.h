/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 SMMU owner readiness producer (freestanding, host-testable). */
#ifndef YUDI_GMU31_SMMU_READY_H
#define YUDI_GMU31_SMMU_READY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_SMMU_READY_VERSION 1u

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t audit_passed;
    uint32_t streams_bound;
    uint32_t context_bank_programmed;
    uint32_t ttbr_nonzero;
    uint32_t fault_count;
    int32_t last_error;
} YudiGmu31SmmuReadyFacts;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t fail_mask;
    uint32_t report;
} YudiGmu31SmmuReadyResult;

enum {
    YUDI_GMU31_SMMU_FAIL_AUDIT = 1u << 0,
    YUDI_GMU31_SMMU_FAIL_STREAMS = 1u << 1,
    YUDI_GMU31_SMMU_FAIL_CONTEXT = 1u << 2,
    YUDI_GMU31_SMMU_FAIL_TTBR = 1u << 3,
    YUDI_GMU31_SMMU_FAIL_FAULT = 1u << 4,
    YUDI_GMU31_SMMU_FAIL_ERROR = 1u << 5,
};

int yudi_gmu31_smmu_ready_eval(const YudiGmu31SmmuReadyFacts *facts,
                               YudiGmu31SmmuReadyResult *out);
int yudi_gmu31_smmu_ready_should_report(
    const YudiGmu31SmmuReadyResult *result);
int yudi_gmu31_smmu_ready_submit(const YudiGmu31SmmuReadyFacts *facts,
                                 YudiGmu31SmmuReadyResult *out);

#ifdef __cplusplus
}
#endif
#endif
