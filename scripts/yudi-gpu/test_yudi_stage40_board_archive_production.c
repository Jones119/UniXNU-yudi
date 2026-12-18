/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Production-build probe: without YUDI_STAGE40_BOARD_HOST_TEST and without the
 * XNU platform provider, yudi_stage40_xnu_census() must fail closed and must
 * not make stage31/stage32 reachable or change release_ready(). */
#include "yudi_stage40_board_archive.h"
#include "yudi_gmu31_board_archive.h"
#include "yudi_icc_release_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* Link-time stubs for the real stage31 gate's low-level calls; production
 * entries must return before reaching either symbol. */
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r)
{
    (void)d; (void)ops; (void)want; (void)ev; (void)poll_count;
    if (r) memset(r, 0, sizeof(*r));
    return YUDI_GMU_IO;
}

uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                         const YudiGmuReleaseEvidence *ev,
                                         YudiGmuStatus *out_status)
{
    (void)want; (void)ev;
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return YUDI_GMU_BLOCK_TRANSPORT;
}

int main(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseBinding binding;

    memset(&source, 0, sizeof(source));
    memset(&binding, 0, sizeof(binding));
    CHECK(yudi_irs_begin(&source) == YUDI_IRS_OK);
    CHECK(yudi_irs_release_ready(&source, &binding) == 0u);

    for (unsigned i = 0; i < 3u; ++i) {
        CHECK(yudi_stage40_xnu_census() ==
              YUDI_STAGE40_BOARD_ERR_UNSUPPORTED);
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
        CHECK(yudi_gmu31_xnu_stage32() ==
              YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
        CHECK(yudi_irs_release_ready(&source, &binding) == 0u);
    }
    printf("PASS: stage40 production-no-backend-fail-closed; stage31/32 unreachable; release_ready=0\n");
    return 0;
}
