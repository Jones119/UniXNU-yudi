/* Production (no readiness seam) host probe for Phase C fail-closed paths.
 * Built without YUDI_IRS_HOST_TEST_READINESS and without any test seam. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "yudi_gmu31_gate.h"
#include "yudi_rpmh_adapter.h"

static const uint8_t session[YUDI_IRS_SESSION_BYTES] = {
    0x4a, 0x3b, 0x58, 0x37, 0xeb, 0xe0, 0x48, 0xb7,
    0x95, 0x4b, 0x80, 0x48, 0x74, 0xe2, 0x5a, 0x01,
};
static const uint8_t topology_bytes[16] = {
    0x59, 0x44, 0x52, 0x53, 0x02, 0x08, 0x10, 0x0d,
    0x00, 0x2a, 0x00, 0x14, 0x01, 0x00, 0x00, 0x07,
};
static const uint8_t cmd_db_bytes[12] = {
    0x43, 0x4d, 0x44, 0x42, 0x09, 0x01, 0x00, 0x03,
    0x81, 0x00, 0x00, 0x2a,
};

static YudiIccReleasePlanSource g_plan;
static unsigned g_start_calls;

YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned count, YudiGmuResult *out)
{
    (void)d; (void)ops; (void)want; (void)ev; (void)count; (void)out;
    ++g_start_calls;
    return YUDI_GMU_IO;
}

uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                         const YudiGmuReleaseEvidence *ev,
                                         YudiGmuStatus *out_status)
{
    (void)want; (void)ev;
    if (out_status) *out_status = YUDI_GMU_OK;
    return YUDI_GMU_BLOCK_NONE;
}

static int provider_snapshot(void *ctx, YudiIccReleasePlanSource *out)
{
    (void)ctx;
    *out = g_plan;
    return 0;
}

typedef struct {
    unsigned calls;
} FakeAdapter;

static int fake_execute(void *ctx, const YudiIccReleaseExecute *request,
                        YudiIccReleaseExecuteResult *result)
{
    FakeAdapter *fake = (FakeAdapter *)ctx;
    (void)request;
    ++fake->calls;
    result->submission = YUDI_IRS_SUBMISSION_SUBMITTED;
    result->complete = 1u;
    result->cleanup_complete = 1u;
    result->transport_rc = 0;
    result->cleanup_rc = 0;
    result->generation_after = request->generation_before;
    return 0;
}

static void setup_source(YudiIccReleaseSource *source)
{
    YudiIccReleaseSnapshotOps ops;
    memset(source, 0, sizeof(*source));
    assert(yudi_irs_begin(source) == YUDI_IRS_OK);
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = provider_snapshot;
    assert(yudi_irs_attach_snapshot_source(source, &ops) == YUDI_IRS_OK);
    memset(&g_plan, 0, sizeof(g_plan));
    memcpy(g_plan.boot_session, session, YUDI_IRS_SESSION_BYTES);
    g_plan.domain = YUDI_IRS_DOMAIN_APPS;
    g_plan.drv = YUDI_RSC_DRV_APPS;
    g_plan.tcs = 1u;
    g_plan.topology_revision = 41;
    g_plan.cmd_db_revision = 9;
    g_plan.topology_snapshot = topology_bytes;
    g_plan.topology_bytes = sizeof(topology_bytes);
    g_plan.cmd_db_snapshot = cmd_db_bytes;
    g_plan.cmd_db_bytes = sizeof(cmd_db_bytes);
    g_plan.software_ledger_generation = 77;
    g_plan.command_count = 2;
    g_plan.commands[0].tcs = 1u;
    g_plan.commands[0].slot = 0u;
    g_plan.commands[0].msgid = 0x10108u;
    g_plan.commands[0].address = 0x12e00u;
    g_plan.commands[0].data = 0x180u;
    g_plan.commands[1].tcs = 1u;
    g_plan.commands[1].slot = 0u;
    g_plan.commands[1].msgid = 0x10108u;
    g_plan.commands[1].address = 0x12e08u;
    g_plan.commands[1].data = 3u;
    assert(yudi_irs_install_plan(source) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(source, 100, 77, 77) == YUDI_IRS_OK);
}

int main(void)
{
    YudiIccReleaseSource source, unattached;
    YudiIccReleaseExpected expected;
    YudiIccReleaseBinding binding, tampered;
    YudiIccReleaseDiagnostics d;
    YudiIccRuntime runtime;
    YudiRscRegistrySnapshot writers;
    FakeAdapter fake;
    YudiIccReleaseTransportOps ops;
    YudiIccReleaseTransportOps real_ops;
    uint64_t transaction = 0;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiGmu31GateRequest zero_req;

    assert(yudi_rpmh_adapter_real_mmio_available() == 0u);
    /* Production compiles no host-test backend branch: reserved test backend
     * value 1 is refused as UNSUPPORTED/BLOCKED even with valid ops ABI. */
    {
        YudiRpmhAdapter adapter;
        YudiRpmhAdapterOps test_ops;
        YudiRpmhPlatformData platform;
        YudiRpmhBcmVoteSpec vote;
        YudiRpmhAdapterResult adapter_result;
        memset(&adapter, 0, sizeof(adapter));
        assert(yudi_rpmh_adapter_init(&adapter) == YUDI_RPMH_ADAPTER_OK);
        memset(&test_ops, 0, sizeof(test_ops));
        test_ops.struct_version = YUDI_RPMH_ADAPTER_VERSION;
        test_ops.struct_size = (uint32_t)sizeof(test_ops);
        test_ops.backend = 1u; /* reserved TEST_OPS value, no macro here */
        memset(&platform, 0, sizeof(platform));
        memset(&vote, 0, sizeof(vote));
        memset(&adapter_result, 0, sizeof(adapter_result));
        assert(yudi_rpmh_adapter_execute(&adapter, &platform, &test_ops,
                                         &vote, 1u, 100u,
                                         &adapter_result) ==
               YUDI_RPMH_ADAPTER_ERR_BACKEND);
        assert(adapter_result.outcome == YUDI_RPMH_OUTCOME_BLOCKED);
        assert(adapter_result.backend == 1u);
        assert(adapter_result.retained == 0u);
    }
    setup_source(&source);
    assert(yudi_irs_expected(&source, &expected) == YUDI_IRS_OK);
    assert(yudi_irs_diagnostics(&source, &d) == YUDI_IRS_OK);
    memset(&writers, 0, sizeof(writers));
    writers.init_state = YUDI_RSC_RUNTIME_READY;
    for (unsigned i = 0; i < 3; ++i) {
        writers.writers[i].registered = 1;
        writers.writers[i].same_lock = 1;
        writers.writers[i].drv = d.drv;
    }
    assert(yudi_irs_transaction_hash(&source, 0x1234, &transaction) ==
           YUDI_IRS_OK);
    memset(&runtime, 0, sizeof(runtime));
    runtime.initialized = 1;
    runtime.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    runtime.lock_domain = YUDI_RSC_LOCK_DOMAIN_APPS;
    runtime.drv = d.drv;
    runtime.state = YUDI_IL_LEASE_HELD;
    runtime.lease_id = 0x1234;
    runtime.owner_id = 7;
    runtime.tcs = d.tcs;
    memcpy(runtime.session, session, YUDI_IRS_SESSION_BYTES);
    runtime.software_generation = d.software_ledger_generation;
    runtime.transaction_hash = transaction;
    runtime.expires_at = 10000;
    memset(&fake, 0, sizeof(fake));
    memset(&ops, 0, sizeof(ops));
    ops.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    ops.adapter_id = "host-fake";
    ops.execute = fake_execute;
    ops.ctx = &fake;
    assert(yudi_irs_attach_transport(&source, &ops) == YUDI_IRS_OK);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(fake.calls == 1u);
    assert(binding.owner_epoch == 1u);
    assert(yudi_irs_revalidate(&source, &expected, &binding, &runtime,
                               &writers, 5000) == YUDI_IRS_OK);
    /* Production readiness has no authorization API: always zero even for a
     * clean, sealed, valid owner-epoch binding. */
    assert(yudi_irs_release_ready(&source, &binding) == 0u);
    tampered = binding;
    tampered.owner_epoch = 2u;
    assert(yudi_irs_binding_validate(&source, &tampered) == YUDI_IRS_ERR_SEAL);
    assert(yudi_irs_revalidate(&source, &expected, &tampered, &runtime,
                               &writers, 5000) == YUDI_IRS_ERR_SEAL);
    assert(yudi_irs_release_ready(&source, &tampered) == 0u);

    /* REAL_RPMH remains unsupported at the attach boundary. */
    setup_source(&unattached);
    memset(&real_ops, 0, sizeof(real_ops));
    real_ops.backend = YUDI_IRS_BACKEND_REAL_RPMH;
    assert(yudi_irs_attach_transport(&unattached, &real_ops) ==
           YUDI_IRS_ERR_UNSUPPORTED);

    /* Production gate compiles/links without seams and refuses a zero ticket
     * before any stage31 call. */
    memset(&ticket, 0, sizeof(ticket));
    memset(&zero_req, 0, sizeof(zero_req));
    assert(yudi_gmu31_ticket_prepare(&zero_req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    assert(g_start_calls == 0u);

    puts("PASS: Phase C production fail-closed probes (no ASan, no CM3)");
    return 0;
}
