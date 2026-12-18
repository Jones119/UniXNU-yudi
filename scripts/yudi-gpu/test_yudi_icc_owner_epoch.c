/* Host-only tests for the ICC owner_epoch producer and sealed binding. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yudi_icc_lease.h"
#include "yudi_icc_release_source.h"
#include "yudi_icc_release_source_test.h"

_Static_assert(sizeof(((YudiIccReleaseBinding *)0)->owner_epoch) == 8,
               "owner_epoch must be 64-bit");
_Static_assert(sizeof(((YudiIccReleaseDiagnostics *)0)->owner_epoch) == 8,
               "diagnostics owner_epoch must be 64-bit");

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

static int provider_snapshot(void *ctx, YudiIccReleasePlanSource *out)
{
    (void)ctx;
    *out = g_plan;
    return 0;
}

typedef struct {
    unsigned calls;
    uint32_t submission;
    uint32_t complete;
    uint32_t cleanup_complete;
    int transport_rc;
    int rc;
} FakeAdapter;

static int fake_execute(void *ctx, const YudiIccReleaseExecute *request,
                        YudiIccReleaseExecuteResult *result)
{
    FakeAdapter *fake = (FakeAdapter *)ctx;
    assert(fake && request && result);
    ++fake->calls;
    result->submission = fake->submission;
    result->complete = fake->complete;
    result->cleanup_complete = fake->cleanup_complete;
    result->transport_rc = fake->transport_rc;
    result->cleanup_rc = 0;
    result->generation_after = request->generation_before;
    return fake->rc;
}

static void fake_init(FakeAdapter *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->submission = YUDI_IRS_SUBMISSION_SUBMITTED;
    fake->complete = 1u;
    fake->cleanup_complete = 1u;
}

static void make_plan(unsigned tcs)
{
    memset(&g_plan, 0, sizeof(g_plan));
    memcpy(g_plan.boot_session, session, YUDI_IRS_SESSION_BYTES);
    g_plan.domain = 0;
    g_plan.drv = YUDI_RSC_DRV_APPS;
    g_plan.tcs = tcs;
    g_plan.topology_revision = 41;
    g_plan.cmd_db_revision = 9;
    g_plan.topology_snapshot = topology_bytes;
    g_plan.topology_bytes = sizeof(topology_bytes);
    g_plan.cmd_db_snapshot = cmd_db_bytes;
    g_plan.cmd_db_bytes = sizeof(cmd_db_bytes);
    g_plan.software_ledger_generation = 77;
    g_plan.command_count = 2;
    g_plan.commands[0].tcs = tcs;
    g_plan.commands[0].slot = 0;
    g_plan.commands[0].msgid = 0x10108;
    g_plan.commands[0].address = 0x12e00;
    g_plan.commands[0].data = 0x180;
    g_plan.commands[1].tcs = tcs;
    g_plan.commands[1].slot = 0;
    g_plan.commands[1].msgid = 0x10108;
    g_plan.commands[1].address = 0x12e08;
    g_plan.commands[1].data = 3;
}

static void setup_source_tcs(YudiIccReleaseSource *source, unsigned tcs)
{
    YudiIccReleaseSnapshotOps ops;
    memset(source, 0, sizeof(*source));
    assert(yudi_irs_begin(source) == YUDI_IRS_OK);
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = provider_snapshot;
    assert(yudi_irs_attach_snapshot_source(source, &ops) == YUDI_IRS_OK);
    make_plan(tcs);
    assert(yudi_irs_install_plan(source) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(source, 100, 77, 77) == YUDI_IRS_OK);
}

static void setup_source(YudiIccReleaseSource *source)
{
    setup_source_tcs(source, 1u);
}

static void diagnostics(const YudiIccReleaseSource *source,
                        YudiIccReleaseDiagnostics *out)
{
    assert(yudi_irs_diagnostics(source, out) == YUDI_IRS_OK);
}

static void make_writers(const YudiIccReleaseSource *source,
                         YudiRscRegistrySnapshot *writers)
{
    YudiIccReleaseDiagnostics d;
    diagnostics(source, &d);
    memset(writers, 0, sizeof(*writers));
    writers->init_state = YUDI_RSC_RUNTIME_READY;
    writers->unregistered_known_writers = 0;
    for (unsigned i = 0; i < 3; ++i) {
        writers->writers[i].registered = 1;
        writers->writers[i].same_lock = 1;
        writers->writers[i].drv = d.drv;
    }
}

static void make_runtime(const YudiIccReleaseSource *source, uint64_t lease_id,
                         YudiIccRuntime *runtime)
{
    YudiIccReleaseDiagnostics d;
    uint64_t transaction;
    diagnostics(source, &d);
    assert(yudi_irs_transaction_hash(source, lease_id, &transaction) ==
           YUDI_IRS_OK);
    memset(runtime, 0, sizeof(*runtime));
    runtime->initialized = 1;
    runtime->purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    runtime->lock_domain = YUDI_RSC_LOCK_DOMAIN_APPS;
    runtime->drv = d.drv;
    runtime->state = YUDI_IL_LEASE_HELD;
    runtime->lease_id = lease_id;
    runtime->owner_id = 7;
    runtime->tcs = d.tcs;
    memcpy(runtime->session, session, YUDI_IRS_SESSION_BYTES);
    runtime->software_generation = d.software_ledger_generation;
    runtime->transaction_hash = transaction;
    runtime->expires_at = 10000;
}

static void attach_fake(YudiIccReleaseSource *source, FakeAdapter *fake)
{
    YudiIccReleaseTransportOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    ops.adapter_id = "host-fake";
    ops.execute = fake_execute;
    ops.ctx = fake;
    assert(yudi_irs_attach_transport(source, &ops) == YUDI_IRS_OK);
}

static YudiIccReleaseBinding fields_clean(void)
{
    YudiIccReleaseBinding f;
    memset(&f, 0, sizeof(f));
    f.submission = YUDI_IRS_SUBMISSION_SUBMITTED;
    f.transport_state = YUDI_IRS_TRANSPORT_COMPLETE;
    f.ddr_state = YUDI_IRS_DDR_COMPLETE;
    f.cleanup_state = YUDI_IRS_CLEANUP_COMPLETE;
    return f;
}

static void setup_executed_tcs(YudiIccReleaseSource *source, unsigned tcs,
                               YudiIccReleaseExpected *expected,
                               YudiRscRegistrySnapshot *writers,
                               YudiIccRuntime *runtime,
                               YudiIccReleaseBinding *binding,
                               FakeAdapter *fake)
{
    setup_source_tcs(source, tcs);
    assert(yudi_irs_expected(source, expected) == YUDI_IRS_OK);
    make_writers(source, writers);
    make_runtime(source, 0x1234, runtime);
    fake_init(fake);
    attach_fake(source, fake);
    assert(yudi_irs_execute(source, runtime, writers, 5000, 1000, binding) ==
           YUDI_IRS_OK);
}

static void setup_executed(YudiIccReleaseSource *source,
                           YudiIccReleaseExpected *expected,
                           YudiRscRegistrySnapshot *writers,
                           YudiIccRuntime *runtime,
                           YudiIccReleaseBinding *binding, FakeAdapter *fake)
{
    setup_executed_tcs(source, 1u, expected, writers, runtime, binding, fake);
}

static void test_owner_epoch_monotonic_stable(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseDiagnostics d;
    uint64_t epoch = 0, transaction = 0;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);

    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 1u);
    /* No ownership change: repeated produce/recompute must not advance. */
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 1u);
    assert(yudi_irs_owner_epoch_recompute(&source, &runtime, &writers,
                                          &epoch) == YUDI_IRS_OK);
    assert(epoch == 1u);

    runtime.owner_id = 8u;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 2u);
    assert(yudi_irs_owner_epoch_recompute(&source, &runtime, &writers,
                                          &epoch) == YUDI_IRS_OK);
    assert(epoch == 2u);

    assert(yudi_irs_transaction_hash(&source, 0x5678, &transaction) ==
           YUDI_IRS_OK);
    runtime.lease_id = 0x5678;
    runtime.transaction_hash = transaction;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 3u);

    runtime.software_generation = 78u; /* generation transition */
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 4u);
    /* Returning to an old tuple advances again; epoch values never replay. */
    runtime.software_generation = 77u;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 5u);

    diagnostics(&source, &d);
    assert(d.owner_epoch == 5u);
    /* Invalid inputs never fabricate or change an epoch. */
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers, NULL) ==
           YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_owner_epoch_recompute(NULL, &runtime, &writers,
                                          &epoch) == YUDI_IRS_ERR_INPUT);
    assert(epoch == 0u);
}

static void test_owner_epoch_persisted_and_revalidated(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseExpected expected;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    YudiIccReleaseDiagnostics d;
    FakeAdapter fake;

    setup_executed(&source, &expected, &writers, &runtime, &binding, &fake);
    assert(binding.owner_epoch == 1u);
    diagnostics(&source, &d);
    assert(d.owner_epoch == 1u);
    assert(yudi_irs_binding_validate(&source, &binding) == YUDI_IRS_OK);
    assert(yudi_irs_revalidate(&source, &expected, &binding, &runtime,
                               &writers, 5000) == YUDI_IRS_OK);

    /* Drift in the private epoch is recomputed and rejected. */
    assert(yudi_irs_test_owner_epoch_drift(&source, 2u) == YUDI_IRS_OK);
    assert(yudi_irs_revalidate(&source, &expected, &binding, &runtime,
                               &writers, 5000) == YUDI_IRS_ERR_GENERATION);
    assert(yudi_irs_test_owner_epoch_drift(&source, 1u) == YUDI_IRS_OK);
    assert(yudi_irs_revalidate(&source, &expected, &binding, &runtime,
                               &writers, 5000) == YUDI_IRS_OK);

    /* Tampered sealed bindings and injected constructor epochs fail closed. */
    {
        YudiIccReleaseBinding tampered = binding;
        tampered.owner_epoch = 0u;
        assert(yudi_irs_binding_validate(&source, &tampered) ==
               YUDI_IRS_ERR_SEAL);
        assert(yudi_irs_revalidate(&source, &expected, &tampered, &runtime,
                                   &writers, 5000) == YUDI_IRS_ERR_SEAL);
        tampered.owner_epoch = 2u;
        assert(yudi_irs_binding_validate(&source, &tampered) ==
               YUDI_IRS_ERR_SEAL);
        tampered.owner_epoch = runtime.lease_id;
        assert(yudi_irs_binding_validate(&source, &tampered) ==
               YUDI_IRS_ERR_SEAL);
        assert(yudi_irs_release_ready(&source, &tampered) == 0u);
    }
    {
        YudiIccReleaseBinding fields = fields_clean();
        YudiIccReleaseBinding out;
        fields.owner_epoch = 9u;
        assert(yudi_irs_test_binding_construct(&source, &expected, &fields,
                                               &out) == YUDI_IRS_ERR_SESSION);
        fields.owner_epoch = runtime.lease_id;
        assert(yudi_irs_test_binding_construct(&source, &expected, &fields,
                                               &out) == YUDI_IRS_ERR_SESSION);
        fields.owner_epoch = 0u;
        assert(yudi_irs_test_binding_construct(&source, &expected, &fields,
                                               &out) == YUDI_IRS_OK);
        assert(out.owner_epoch == binding.owner_epoch);
    }
}

static void test_owner_epoch_cross_source_binding(void)
{
    YudiIccReleaseSource a, b;
    YudiIccReleaseExpected ea, eb;
    YudiRscRegistrySnapshot wa, wb;
    YudiIccRuntime ra, rb;
    YudiIccReleaseBinding ba, bb;
    FakeAdapter fa, fb;

    setup_executed(&a, &ea, &wa, &ra, &ba, &fa);
    setup_executed(&b, &eb, &wb, &rb, &bb, &fb);
    assert(ba.owner_epoch == 1u && bb.owner_epoch == 1u);
    /* Same numeric epoch does not make a binding portable across sources
     * (boot-session generation differs before the source-secret seal check). */
    assert(yudi_irs_revalidate(&a, &ea, &bb, &ra, &wa, 5000) ==
           YUDI_IRS_ERR_SESSION);
    assert(yudi_irs_revalidate(&b, &eb, &ba, &rb, &wb, 5000) ==
           YUDI_IRS_ERR_SESSION);
    assert(yudi_irs_binding_validate(&a, &bb) == YUDI_IRS_ERR_SESSION);
    assert(yudi_irs_binding_validate(&b, &ba) == YUDI_IRS_ERR_SESSION);
    assert(yudi_irs_release_ready(&a, &bb) == 0u);
    assert(yudi_irs_release_ready(&b, &ba) == 0u);
}

static void test_owner_epoch_wrap_fail_closed(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseDiagnostics d;
    uint64_t epoch = 0;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    assert(yudi_irs_test_owner_epoch_seed(&source, &runtime, &writers,
                                          UINT64_MAX) == YUDI_IRS_OK);
    assert(yudi_irs_owner_epoch_recompute(&source, &runtime, &writers,
                                          &epoch) == YUDI_IRS_OK);
    assert(epoch == UINT64_MAX);
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == UINT64_MAX);

    /* A real ownership transition at UINT64_MAX must fail, never wrap. */
    runtime.owner_id = 8u;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_ERR_GENERATION);
    assert(epoch == 0u);
    diagnostics(&source, &d);
    assert(d.owner_epoch == UINT64_MAX);
    assert(yudi_irs_owner_epoch_recompute(&source, &runtime, &writers,
                                          &epoch) == YUDI_IRS_ERR_GENERATION);
    assert(epoch == 0u);

    /* UINT64_MAX-1 advances exactly once to UINT64_MAX, then refuses. */
    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    assert(yudi_irs_test_owner_epoch_seed(&source, &runtime, &writers,
                                          UINT64_MAX - 1u) == YUDI_IRS_OK);
    runtime.owner_id = 8u;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == UINT64_MAX);
    runtime.owner_id = 9u;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_ERR_GENERATION);
    diagnostics(&source, &d);
    assert(d.owner_epoch == UINT64_MAX);
    /* Zero seed is rejected as invalid, not treated as wrap/reset. */
    assert(yudi_irs_test_owner_epoch_seed(&source, &runtime, &writers, 0u) ==
           YUDI_IRS_ERR_INPUT);
}

static void test_owner_epoch_retained_and_reset(void)
{
    YudiIccReleaseSource source, second;
    YudiIccReleaseExpected expected;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    YudiIccReleaseDiagnostics d;
    FakeAdapter fake;
    uint64_t epoch = 0;

    setup_source(&source);
    assert(yudi_irs_expected(&source, &expected) == YUDI_IRS_OK);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.complete = 0u; /* submitted but never complete -> retained */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.owner_epoch == 1u);
    diagnostics(&source, &d);
    assert(d.retained == 1u && d.tcs_blocked == 1u && d.owner_epoch == 1u);

    /* Retained source refuses a new epoch before any ownership check. */
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_ERR_RETAINED);
    assert(epoch == 0u);
    assert(yudi_irs_test_release_reset(&source) == YUDI_IRS_OK);
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_ERR_RETAINED);
    diagnostics(&source, &d);
    assert(d.retained == 1u && d.owner_epoch == 1u);

    /* Global TCS quarantine blocks a second source from producing one. */
    setup_source(&second);
    make_writers(&second, &writers);
    make_runtime(&second, 0x1234, &runtime);
    assert(yudi_irs_owner_epoch_produce(&second, &runtime, &writers,
                                        &epoch) == YUDI_IRS_ERR_RUNTIME);
    assert(epoch == 0u);

    /* Clean source on a different TCS: runtime reset/zeroing cannot rewind or
     * advance the epoch. */
    setup_executed_tcs(&second, 0u, &expected, &writers, &runtime, &binding,
                       &fake);
    assert(binding.owner_epoch == 1u);
    memset(&runtime, 0, sizeof(runtime));
    assert(yudi_irs_owner_epoch_produce(&second, &runtime, &writers,
                                        &epoch) == YUDI_IRS_ERR_RUNTIME);
    assert(yudi_irs_owner_epoch_recompute(&second, &runtime, &writers,
                                          &epoch) == YUDI_IRS_ERR_RUNTIME);
    diagnostics(&second, &d);
    assert(d.owner_epoch == 1u);
    assert(yudi_irs_revalidate(&second, &expected, &binding, &runtime,
                               &writers, 5000) == YUDI_IRS_ERR_RUNTIME);
    assert(yudi_irs_execute(&second, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_STATE);
    diagnostics(&second, &d);
    assert(d.owner_epoch == 1u);
}

static void test_owner_epoch_replay_old_binding(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseExpected expected;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding old_binding, tampered;
    FakeAdapter fake;
    uint64_t epoch = 0;
    uint64_t transaction = 0;

    setup_executed(&source, &expected, &writers, &runtime, &old_binding,
                   &fake);
    assert(old_binding.owner_epoch == 1u);
    /* Ownership changes after execution; the old binding cannot be replayed
     * even if the runtime is presented with the new owner/lease. */
    runtime.owner_id = 8u;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 2u);
    assert(yudi_irs_revalidate(&source, &expected, &old_binding, &runtime,
                               &writers, 5000) == YUDI_IRS_ERR_RUNTIME);
    tampered = old_binding;
    tampered.owner_id = 8u;
    tampered.owner_epoch = 2u;
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_SEAL);

    /* Reacquire with a new lease and replay the old binding: rejected. */
    assert(yudi_irs_transaction_hash(&source, 0x9999, &transaction) ==
           YUDI_IRS_OK);
    runtime.lease_id = 0x9999;
    runtime.transaction_hash = transaction;
    assert(yudi_irs_owner_epoch_produce(&source, &runtime, &writers,
                                        &epoch) == YUDI_IRS_OK);
    assert(epoch == 3u);
    assert(yudi_irs_revalidate(&source, &expected, &old_binding, &runtime,
                               &writers, 5000) == YUDI_IRS_ERR_RUNTIME);
}

typedef void (*TestFn)(void);

static int run_test(const char *name, TestFn fn)
{
    pid_t pid = fork();
    int status = 0;
    if (pid == 0) {
        fn();
        _exit(0);
    }
    assert(pid > 0);
    assert(waitpid(pid, &status, 0) == pid);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "FAIL: %s\n", name);
        return 1;
    }
    printf("PASS: %s\n", name);
    return 0;
}

int main(void)
{
    int failed = 0;
    failed += run_test("owner-epoch-monotonic-stable",
                       test_owner_epoch_monotonic_stable);
    failed += run_test("owner-epoch-persisted-revalidated",
                       test_owner_epoch_persisted_and_revalidated);
    failed += run_test("owner-epoch-cross-source-binding",
                       test_owner_epoch_cross_source_binding);
    failed += run_test("owner-epoch-wrap-fail-closed",
                       test_owner_epoch_wrap_fail_closed);
    failed += run_test("owner-epoch-retained-reset",
                       test_owner_epoch_retained_and_reset);
    failed += run_test("owner-epoch-replay-old-binding",
                       test_owner_epoch_replay_old_binding);
    if (failed) {
        fprintf(stderr, "icc owner epoch host tests: %d FAILED\n", failed);
        return 1;
    }
    puts("PASS: ICC owner_epoch producer, sealing and replay negatives");
    return 0;
}
