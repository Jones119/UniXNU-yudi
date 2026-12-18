/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host-test-only RPMh adapter backend declarations. The fake register-ops
 * backend exists only when YUDI_RPMH_ADAPTER_HOST_TEST is defined in a test
 * build; production defines no such macro, refuses every backend as
 * UNSUPPORTED/BLOCKED, and must not export yudi_rpmh_adapter_test_*.
 */
#ifndef YUDI_RPMH_ADAPTER_TEST_H
#define YUDI_RPMH_ADAPTER_TEST_H

#include "yudi_rpmh_adapter.h"

#if !defined(YUDI_RPMH_ADAPTER_HOST_TEST)
#error "RPMh adapter test backend requires YUDI_RPMH_ADAPTER_HOST_TEST"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RPMH_BACKEND_TEST_OPS 1u

unsigned yudi_rpmh_adapter_test_backend_enabled(void);

#ifdef __cplusplus
}
#endif
#endif
