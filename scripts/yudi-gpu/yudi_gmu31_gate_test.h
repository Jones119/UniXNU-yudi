/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host-test-only stage31 gate seam declarations. Requires all three test
 * build macros; production headers do not expose these symbols and production
 * objects must not export yudi_gmu31_test_*.
 */
#ifndef YUDI_GMU31_GATE_TEST_H
#define YUDI_GMU31_GATE_TEST_H

#include "yudi_gmu31_gate.h"

#if !defined(YUDI_IRS_TRUSTED_PLATFORM) || \
    !defined(YUDI_IRS_HOST_TEST_READINESS) || \
    !defined(YUDI_IRS_HOST_TEST_SEAM)
#error "GMU31 gate test seam requires TRUSTED_PLATFORM + HOST_TEST_READINESS + HOST_TEST_SEAM"
#endif

#ifdef __cplusplus
extern "C" {
#endif

void yudi_gmu31_test_decision_set(unsigned prepared, uint32_t cm3_reset,
                                  unsigned device_poisoned);
void yudi_gmu31_test_decision_reset(void);

#ifdef __cplusplus
}
#endif
#endif
