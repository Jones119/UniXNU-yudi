/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the production weak-provider path in the GMU31 board archive.
 *
 * Defines the strong provider symbol the production archive resolves weakly
 * and verifies boot-arg/disabled caching, not-prepared retention, stage32
 * ordering, and malformed provider/backend fail-closed handling. Gate calls
 * are stubbed and must never be reached in these scenarios. */
#include "yudi_gmu31_board_archive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int g_provider_rc;
static int g_provider_null;
static int g_boot_rc;
static int g_prepared_rc;
static unsigned g_boot_calls;
static unsigned g_prepared_calls;
static unsigned g_request_calls;
static unsigned g_inputs_calls;

static int fake_boot_arg(void *cookie)
{
    (void)cookie;
    ++g_boot_calls;
    return g_boot_rc;
}

static int fake_prepared(void *cookie)
{
    (void)cookie;
    ++g_prepared_calls;
    return g_prepared_rc;
}

static int fake_stage31_request(void *cookie,
                                const YudiGmu31GateRequest **out_request)
{
    (void)cookie;
    ++g_request_calls;
    if (out_request) *out_request = NULL;
    return -1;
}

static int fake_stage32_inputs(void *cookie,
                               YudiGmu31ArchiveStage32Input *out_inputs)
{
    (void)cookie;
    ++g_inputs_calls;
    if (out_inputs) memset(out_inputs, 0, sizeof(*out_inputs));
    return -1;
}

static YudiGmu31ArchiveBackend g_backend = {
    YUDI_GMU31_ARCHIVE_BACKEND_VERSION,
    (uint32_t)sizeof(YudiGmu31ArchiveBackend),
    NULL,
    fake_boot_arg,
    fake_prepared,
    fake_stage31_request,
    fake_stage32_inputs,
};

int yudi_gmu31_xnu_platform_backend(const YudiGmu31ArchiveBackend **out)
{
    if (g_provider_rc) return g_provider_rc;
    if (g_provider_null || !out) return 0;
    *out = &g_backend;
    return 0;
}

/* Link-time stubs; these scenarios must fail before any gate/start call. */
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r)
{
    (void)d; (void)ops; (void)want; (void)ev; (void)poll_count;
    if (r) memset(r, 0, sizeof(*r));
    fprintf(stderr, "unreachable gate start call\n");
    exit(90);
}

uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                         const YudiGmuReleaseEvidence *ev,
                                         YudiGmuStatus *out_status)
{
    (void)want; (void)ev;
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return YUDI_GMU_BLOCK_TRANSPORT;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    if (strcmp(argv[1], "disabled") == 0) {
        g_boot_rc = 0;
        g_prepared_rc = 1;
        CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
        CHECK(g_boot_calls == 1u && g_prepared_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_DISABLED);
        CHECK(g_boot_calls == 1u && g_prepared_calls == 0u);
    } else if (strcmp(argv[1], "not_prepared") == 0) {
        g_boot_rc = 1;
        g_prepared_rc = 0;
        CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED);
        CHECK(g_boot_calls == 1u && g_prepared_calls == 1u);
        CHECK(g_request_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
        CHECK(g_prepared_calls == 1u && g_inputs_calls == 0u);
    } else if (strcmp(argv[1], "order") == 0) {
        g_boot_rc = 1;
        g_prepared_rc = 1;
        CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_ORDER);
        CHECK(g_boot_calls == 1u && g_prepared_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_RETAINED);
        CHECK(g_prepared_calls == 0u);
    } else if (strcmp(argv[1], "bad_provider") == 0) {
        g_provider_rc = -1;
        CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
        CHECK(g_boot_calls == 0u && g_prepared_calls == 0u);
        CHECK(yudi_gmu31_xnu_stage32() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
    } else if (strcmp(argv[1], "null_provider") == 0) {
        g_provider_null = 1;
        CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
        CHECK(g_boot_calls == 0u);
    } else if (strcmp(argv[1], "invalid_backend") == 0) {
        g_backend.struct_version = YUDI_GMU31_ARCHIVE_BACKEND_VERSION + 1u;
        CHECK(yudi_gmu31_xnu_stage31() == YUDI_GMU31_ARCHIVE_ERR_BACKEND);
        CHECK(g_boot_calls == 0u);
    } else {
        return 2;
    }
    return 0;
}
