/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host-test-only ICC release-source seam declarations.
 *
 * Kept out of the production header so ordinary consumers cannot see or link
 * the construct/authorize/reset/owner-epoch fixture symbols. Requires all three
 * test build macros: TRUSTED_PLATFORM, HOST_TEST_READINESS and HOST_TEST_SEAM.
 * Production objects define none of them and the arm64 symbol gate verifies no
 * yudi_irs_test_* symbol is exported.
 */
#ifndef YUDI_ICC_RELEASE_SOURCE_TEST_H
#define YUDI_ICC_RELEASE_SOURCE_TEST_H

#include "yudi_icc_release_source.h"

#if !defined(YUDI_IRS_TRUSTED_PLATFORM) || \
    !defined(YUDI_IRS_HOST_TEST_READINESS) || \
    !defined(YUDI_IRS_HOST_TEST_SEAM)
#error "ICC release-source test seam requires TRUSTED_PLATFORM + HOST_TEST_READINESS + HOST_TEST_SEAM"
#endif

#ifdef __cplusplus
extern "C" {
#endif

int yudi_irs_test_binding_construct(YudiIccReleaseSource *source,
                                    const YudiIccReleaseExpected *expected,
                                    const YudiIccReleaseBinding *fields,
                                    YudiIccReleaseBinding *out_binding);
int yudi_irs_test_release_authorize(YudiIccReleaseSource *source,
                                    const YudiIccReleaseBinding *binding);
int yudi_irs_test_release_reset(YudiIccReleaseSource *source);
/* Host-only owner-epoch fixtures: seed a near-wrap history or drift the
 * private epoch to prove revalidate/gate recompute and reject. */
int yudi_irs_test_owner_epoch_seed(YudiIccReleaseSource *source,
                                   const YudiIccRuntime *runtime,
                                   const YudiRscRegistrySnapshot *writers,
                                   uint64_t epoch);
int yudi_irs_test_owner_epoch_drift(YudiIccReleaseSource *source,
                                    uint64_t epoch);

#ifdef __cplusplus
}
#endif
#endif
