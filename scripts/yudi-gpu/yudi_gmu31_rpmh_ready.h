/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 RPMH owner readiness producer (freestanding, host-testable). */
#ifndef YUDI_GMU31_RPMH_READY_H
#define YUDI_GMU31_RPMH_READY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_RPMH_READY_VERSION 1u
#define YUDI_GMU31_RPMH_EXPECTED_DRV_ID 2u

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t transport_ready;
    uint32_t drv_id;
    uint32_t active_tcs_completed;
    uint32_t irq_or_poll_acked;
    uint32_t in_flight;
    int32_t last_error;
} YudiGmu31RpmhReadyFacts;

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t fail_mask;
    uint32_t report;
} YudiGmu31RpmhReadyResult;

enum {
    YUDI_GMU31_RPMH_FAIL_TRANSPORT = 1u << 0,
    YUDI_GMU31_RPMH_FAIL_DRV_ID = 1u << 1,
    YUDI_GMU31_RPMH_FAIL_TCS = 1u << 2,
    YUDI_GMU31_RPMH_FAIL_ACK = 1u << 3,
    YUDI_GMU31_RPMH_FAIL_IN_FLIGHT = 1u << 4,
    YUDI_GMU31_RPMH_FAIL_ERROR = 1u << 5,
};

int yudi_gmu31_rpmh_ready_eval(const YudiGmu31RpmhReadyFacts *facts,
                               YudiGmu31RpmhReadyResult *out);
int yudi_gmu31_rpmh_ready_should_report(
    const YudiGmu31RpmhReadyResult *result);
int yudi_gmu31_rpmh_ready_submit(const YudiGmu31RpmhReadyFacts *facts,
                                 YudiGmu31RpmhReadyResult *out);

#ifdef __cplusplus
}
#endif
#endif
