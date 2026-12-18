/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Production-build probe: without YUDI_STAGE40_BOARD_HOST_TEST and without the
 * XNU platform provider, yudi_stage40_xnu_census() must fail closed and must
 * not make stage31/stage32 reachable or change release_ready(). */
#include "yudi_stage40_board_archive.h"
#include "yudi_gmu31_board_archive.h"
#include "yudi_icc_release_source.h"
#include "yudi_icc_lease.h"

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

static void check_eligibility_zero(void)
{
    static const YudiIccLeaseCommand command = {
        0u, 0u, 0x10108u, 0x42e00u, 1u
    };
    YudiIccLeaseModel model;
    YudiIccLeasePlan plan;
    YudiIccLeaseInput in;
    YudiIccLeaseResult result;

    memset(&plan, 0, sizeof(plan));
    plan.topology_revision = 40u;
    plan.cmd_db_revision = 7u;
    memset(plan.topology_hash, 0x11, sizeof(plan.topology_hash));
    memset(plan.cmd_db_hash, 0x22, sizeof(plan.cmd_db_hash));
    memset(plan.plan_hash, 0x33, sizeof(plan.plan_hash));
    memcpy(&plan.commands[0], &command, sizeof(command));
    plan.command_count = 1u;
    yudi_il_model_init(&model);
    CHECK(yudi_il_set_plan(&model, &plan) == YUDI_IL_OK);

    memset(&in, 0, sizeof(in));
    memset(in.boot_session, 0x42, sizeof(in.boot_session));
    memcpy(in.lease.boot_session, in.boot_session,
           sizeof(in.lease.boot_session));
    in.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    in.lease.purpose = in.purpose;
    in.read_sequence = 100u;
    in.software_ledger_generation = 9u;
    in.observed_software_generation = 9u;
    in.current_software_generation = 9u;
    in.software_generation_after = 9u;
    in.topology_revision = 40u;
    in.cmd_db_revision = 7u;
    memset(in.topology_hash, 0x11, sizeof(in.topology_hash));
    memset(in.cmd_db_hash, 0x22, sizeof(in.cmd_db_hash));
    memset(in.transaction_hash, 0x44, sizeof(in.transaction_hash));
    in.lease.lease_id = 501u;
    in.lease.state = YUDI_IL_LEASE_HELD;
    in.lease.scope = YUDI_IL_SCOPE_KNOWN_WRITERS;
    in.lease.owner_id = 1u;
    in.lease.software_generation = 9u;
    memset(in.lease.plan_hash, 0x33, sizeof(in.lease.plan_hash));
    memset(in.lease.transaction_hash, 0x44,
           sizeof(in.lease.transaction_hash));
    in.lease.expires_at = 1000u;
    in.now_monotonic = 500u;
    memcpy(&in.commands[0], &command, sizeof(command));
    in.command_count = 1u;
    in.writers[0].writer_id = 1u;
    in.writers[0].uses_same_lock_entry = 1u;
    in.writer_count = 1u;
    in.shared_lock_state = YUDI_IL_LOCK_OBSERVED;
    in.shared_lock_evidence = YUDI_IL_LOCK_EVIDENCE_RUNTIME_REGISTRY;
    in.unknown_writers = YUDI_IL_UNKNOWN_NO_OTHER_WRITERS;
    in.same_drv_unregistered_writers = 0u;
    in.submitted = 1u;
    in.completed = 1u;
    in.cleanup_complete = 1u;
    in.transport_backend = YUDI_IL_TRANSPORT_REAL_RPMH;

    memset(&result, 0xa5, sizeof(result));
    CHECK(yudi_il_evaluate(&model, &in, &result) == YUDI_IL_OK);
    CHECK(result.scoped_transfer_eligible == 0u);
    CHECK(result.global_commit_eligible == 0u);
    CHECK(result.stage31_release_eligible == 0u);
}

int main(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseBinding binding;

    memset(&source, 0, sizeof(source));
    memset(&binding, 0, sizeof(binding));
    CHECK(yudi_irs_begin(&source) == YUDI_IRS_OK);
    CHECK(yudi_irs_release_ready(&source, &binding) == 0u);
    check_eligibility_zero();

    for (unsigned i = 0; i < 3u; ++i) {
        CHECK(yudi_stage40_xnu_census() ==
              YUDI_STAGE40_BOARD_ERR_UNSUPPORTED);
        CHECK(yudi_gmu31_xnu_stage31() ==
              YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
        CHECK(yudi_gmu31_xnu_stage32() ==
              YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED);
        CHECK(yudi_irs_release_ready(&source, &binding) == 0u);
        check_eligibility_zero();
    }
    printf("PASS: stage40 production-no-backend-fail-closed; stage31/32 unreachable; "
           "release_ready=0; scoped/global/stage31_eligible=0\n");
    return 0;
}
