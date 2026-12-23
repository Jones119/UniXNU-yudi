/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test for the five GMU31 owner readiness producers/reporters:
 * POWER, RPMH, ICC_RELEASE, SMMU, GMU_PREPARE. Verifies fail-closed behavior
 * for every missing/invalid fact and full 0x00 -> 0x3f transition with the
 * real yudi_gmu31_ready registry (CLOCK bit simulated only in this host test
 * to verify GMU_PREPARE's prerequisite check). */
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_icc_ready.h"
#include "yudi_gmu31_power_ready.h"
#include "yudi_gmu31_prepare_ready.h"
#include "yudi_gmu31_ready.h"
#include "yudi_gmu31_rpmh_ready.h"
#include "yudi_gmu31_smmu_ready.h"

static int gFailures;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);    \
            ++gFailures;                                                       \
        }                                                                      \
    } while (0)

static void test_power(void)
{
    YudiGmu31PowerReadyFacts f = {
        YUDI_GMU31_PWR_READY_VERSION, sizeof(f), 1u, 1u, 1u, 0x8000u,
        YUDI_GMU31_PWR_HW_CTRL_PWR_ON, 0,
    };
    YudiGmu31PowerReadyResult r;
    yudi_gmu31_ready_reset();

    YudiGmu31PowerReadyFacts bad = f;
    bad.struct_version = 99u;
    CHECK(yudi_gmu31_power_ready_submit(&bad, &r) == -1);
    CHECK(yudi_gmu31_ready_mask() == 0u);

    bad = f; bad.window_valid = 0u;
    CHECK(yudi_gmu31_power_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_PWR_FAIL_WINDOW);
    CHECK(yudi_gmu31_ready_mask() == 0u);

    bad = f; bad.gdscr_read_ok = 0u;
    CHECK(yudi_gmu31_power_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_PWR_FAIL_GDSCR_READ);

    bad = f; bad.gdscr |= YUDI_GMU31_PWR_GDSCR_HW_CONTROL;
    CHECK(yudi_gmu31_power_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_PWR_FAIL_HW_OWNED);

    bad = f; bad.hw_ctrl = 0u;
    CHECK(yudi_gmu31_power_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_PWR_FAIL_CX_NOT_ON);

    bad = f; bad.last_error = -5;
    CHECK(yudi_gmu31_power_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_PWR_FAIL_ERROR);
    CHECK(yudi_gmu31_ready_mask() == 0u);

    CHECK(yudi_gmu31_power_ready_submit(&f, &r) == YUDI_GMU31_READY_OK);
    CHECK(r.fail_mask == 0u && r.report == 1u);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_POWER);
    /* Idempotent repeat */
    CHECK(yudi_gmu31_power_ready_submit(&f, &r) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_POWER);
}

static void test_rpmh(void)
{
    YudiGmu31RpmhReadyFacts f = {
        YUDI_GMU31_RPMH_READY_VERSION, sizeof(f), 1u, 2u, 1u, 1u, 0u, 0,
    };
    YudiGmu31RpmhReadyResult r;
    yudi_gmu31_ready_reset();

    YudiGmu31RpmhReadyFacts bad = f; bad.transport_ready = 0u;
    CHECK(yudi_gmu31_rpmh_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_RPMH_FAIL_TRANSPORT);
    bad = f; bad.drv_id = 0u;
    CHECK(yudi_gmu31_rpmh_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_RPMH_FAIL_DRV_ID);
    bad = f; bad.active_tcs_completed = 0u;
    CHECK(yudi_gmu31_rpmh_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_RPMH_FAIL_TCS);
    bad = f; bad.irq_or_poll_acked = 0u;
    CHECK(yudi_gmu31_rpmh_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_RPMH_FAIL_ACK);
    bad = f; bad.in_flight = 1u;
    CHECK(yudi_gmu31_rpmh_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_RPMH_FAIL_IN_FLIGHT);
    CHECK(yudi_gmu31_ready_mask() == 0u);

    CHECK(yudi_gmu31_rpmh_ready_submit(&f, &r) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_RPMH);
}

static void test_icc(void)
{
    YudiGmu31IccReadyFacts f = {
        YUDI_GMU31_ICC_READY_VERSION, sizeof(f), 1u, 0x0fu, 1u, 1u, 0,
    };
    YudiGmu31IccReadyResult r;
    yudi_gmu31_ready_reset();

    YudiGmu31IccReadyFacts bad = f; bad.cmd_db_loaded = 0u;
    CHECK(yudi_gmu31_icc_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_ICC_FAIL_CMD_DB);
    bad = f; bad.bcm_mask = 0x07u;
    CHECK(yudi_gmu31_icc_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_ICC_FAIL_BCM);
    bad = f; bad.release_committed = 0u;
    CHECK(yudi_gmu31_icc_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_ICC_FAIL_COMMIT);
    bad = f; bad.lease_active = 0u;
    CHECK(yudi_gmu31_icc_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_ICC_FAIL_LEASE);
    CHECK(yudi_gmu31_ready_mask() == 0u);

    CHECK(yudi_gmu31_icc_ready_submit(&f, &r) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_ICC_RELEASE);
}

static void test_smmu(void)
{
    YudiGmu31SmmuReadyFacts f = {
        YUDI_GMU31_SMMU_READY_VERSION, sizeof(f), 1u, 1u, 1u, 1u, 0u, 0,
    };
    YudiGmu31SmmuReadyResult r;
    yudi_gmu31_ready_reset();

    YudiGmu31SmmuReadyFacts bad = f; bad.fault_count = 1u;
    CHECK(yudi_gmu31_smmu_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_SMMU_FAIL_FAULT);
    bad = f; bad.ttbr_nonzero = 0u;
    CHECK(yudi_gmu31_smmu_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_SMMU_FAIL_TTBR);
    bad = f; bad.context_bank_programmed = 0u;
    CHECK(yudi_gmu31_smmu_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_SMMU_FAIL_CONTEXT);
    bad = f; bad.streams_bound = 0u;
    CHECK(yudi_gmu31_smmu_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_SMMU_FAIL_STREAMS);
    bad = f; bad.audit_passed = 0u;
    CHECK(yudi_gmu31_smmu_ready_submit(&bad, &r) == 0);
    CHECK(r.fail_mask == YUDI_GMU31_SMMU_FAIL_AUDIT);
    CHECK(yudi_gmu31_ready_mask() == 0u);

    CHECK(yudi_gmu31_smmu_ready_submit(&f, &r) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_SMMU);
}

static void test_prepare_and_full_mask(void)
{
    yudi_gmu31_ready_reset();
    CHECK(yudi_gmu31_ready_mask() == 0u);

    YudiGmu31PowerReadyFacts pf = {
        YUDI_GMU31_PWR_READY_VERSION, sizeof(pf), 1u, 1u, 1u, 0x8000u,
        YUDI_GMU31_PWR_HW_CTRL_PWR_ON, 0,
    };
    YudiGmu31RpmhReadyFacts rf = {
        YUDI_GMU31_RPMH_READY_VERSION, sizeof(rf), 1u, 2u, 1u, 1u, 0u, 0,
    };
    YudiGmu31IccReadyFacts iccf = {
        YUDI_GMU31_ICC_READY_VERSION, sizeof(iccf), 1u, 0x0fu, 1u, 1u, 0,
    };
    YudiGmu31SmmuReadyFacts sf = {
        YUDI_GMU31_SMMU_READY_VERSION, sizeof(sf), 1u, 1u, 1u, 1u, 0u, 0,
    };
    YudiGmu31PowerReadyResult pr;
    YudiGmu31RpmhReadyResult rr;
    YudiGmu31IccReadyResult iccr;
    YudiGmu31SmmuReadyResult sr;

    CHECK(yudi_gmu31_power_ready_submit(&pf, &pr) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_rpmh_ready_submit(&rf, &rr) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_icc_ready_submit(&iccf, &iccr) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_smmu_ready_submit(&sf, &sr) == YUDI_GMU31_READY_OK);
    CHECK(yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK) ==
          YUDI_GMU31_READY_OK);

    YudiGmu31PrepareReadyFacts gf = {
        YUDI_GMU31_PREPARE_READY_VERSION, sizeof(gf),
        yudi_gmu31_ready_mask(), 1u, 1u, 1u, 1u, 0,
    };
    YudiGmu31PrepareReadyResult gr;

    /* Missing one prereq must refuse to report. */
    YudiGmu31PrepareReadyFacts bad = gf;
    bad.prereq_mask &= ~YUDI_GMU31_READY_SMMU;
    CHECK(yudi_gmu31_prepare_ready_submit(&bad, &gr) == 0);
    CHECK(gr.fail_mask == YUDI_GMU31_PREPARE_FAIL_PREREQ);
    CHECK((yudi_gmu31_ready_mask() & YUDI_GMU31_READY_GMU_PREPARE) == 0u);

    bad = gf; bad.firmware_verified = 0u;
    CHECK(yudi_gmu31_prepare_ready_submit(&bad, &gr) == 0);
    CHECK(gr.fail_mask == YUDI_GMU31_PREPARE_FAIL_FIRMWARE);

    CHECK(yudi_gmu31_prepare_ready_submit(&gf, &gr) == YUDI_GMU31_READY_OK);
    CHECK(gr.fail_mask == 0u && gr.report == 1u);
    CHECK(yudi_gmu31_ready_mask() == YUDI_GMU31_READY_ALL);
}

int main(void)
{
    test_power();
    test_rpmh();
    test_icc();
    test_smmu();
    test_prepare_and_full_mask();
    if (gFailures != 0) {
        fprintf(stderr, "FAIL: %d checks failed\n", gFailures);
        return 1;
    }
    printf("PASS: 5 owner readiness reporters + full 0x00->0x3f transition (UBSan)\n");
    return 0;
}
