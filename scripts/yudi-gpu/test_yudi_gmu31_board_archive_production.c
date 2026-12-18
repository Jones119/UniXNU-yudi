/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Production-build probe: without YUDI_GMU31_ARCHIVE_HOST_TEST and with no
 * registered board backend, both weak entry symbols must fail closed. */
#include "yudi_gmu31_board_archive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* Link-time stubs for the real gate's low-level calls; production archive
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
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
        CHECK(yudi_gmu31_xnu_stage32() ==
              YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
        CHECK(yudi_irs_release_ready(&source, &binding) == 0u);
    }
    printf("PASS: production-no-backend-fail-closed\n");
    return 0;
}
