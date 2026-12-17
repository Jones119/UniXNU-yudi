/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only negative tests; forked children isolate boot-lifetime state. */
#define _POSIX_C_SOURCE 200809L
/*
 * Host negative tests for the ICC/transport release-source binding.
 *
 * These tests prove provenance and fail-closed behaviour only. A passing
 * fake-adapter run is HOST evidence; it never authenticates a real transport
 * and never makes a release ready.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yudi_icc_lease.h"
#include "yudi_icc_release_source.h"

static const uint8_t session[YUDI_IRS_SESSION_BYTES] = {
    0x4a, 0x3b, 0x58, 0x37, 0xeb, 0xe0, 0x48, 0xb7,
    0x95, 0x4b, 0x80, 0x48, 0x74, 0xe2, 0x5a, 0x01,
};
static const uint8_t other_session[YUDI_IRS_SESSION_BYTES] = {
    0x12, 0x3e, 0x45, 0x67, 0xe8, 0x9b, 0x12, 0xd3,
    0xa4, 0x56, 0x42, 0x66, 0x14, 0x17, 0x40, 0x00,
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
static int g_provider_rc;
static unsigned g_provider_calls;

static int provider_snapshot(void *ctx, YudiIccReleasePlanSource *out)
{
    (void)ctx;
    ++g_provider_calls;
    if (g_provider_rc) return g_provider_rc;
    *out = g_plan;
    return 0;
}

static unsigned g_other_provider_calls;

static int other_provider(void *ctx, YudiIccReleasePlanSource *out)
{
    (void)ctx;
    ++g_other_provider_calls;
    *out = g_plan;
    return 0;
}

typedef struct {
    unsigned calls;
    int rc;
    uint32_t submission;
    uint32_t complete;
    uint32_t cleanup_complete;
    int transport_rc;
    int cleanup_rc;
    uint64_t generation_delta;
    unsigned force_zero_generation;
    unsigned saw_plan_hash;
} FakeAdapter;

static int fake_execute(void *ctx, const YudiIccReleaseExecute *request,
                        YudiIccReleaseExecuteResult *result)
{
    FakeAdapter *fake = (FakeAdapter *)ctx;
    uint8_t hash_bits = 0;
    assert(fake && request && result);
    assert(request->command_count > 0 && request->commands);
    assert(request->tcs < YUDI_IL_TCS_COUNT);
    for (unsigned i = 0; i < YUDI_IRS_HASH_BYTES; ++i)
        hash_bits |= request->plan_hash[i];
    fake->saw_plan_hash = hash_bits != 0;
    ++fake->calls;
    result->submission = fake->submission;
    result->complete = fake->complete;
    result->cleanup_complete = fake->cleanup_complete;
    result->transport_rc = fake->transport_rc;
    result->cleanup_rc = fake->cleanup_rc;
    result->generation_after =
        fake->force_zero_generation
            ? 0
            : request->generation_before + fake->generation_delta;
    return fake->rc;
}

static void fake_init(FakeAdapter *fake)
{
    memset(fake, 0, sizeof(*fake));
    fake->rc = 0;
    fake->submission = YUDI_IRS_SUBMISSION_SUBMITTED;
    fake->complete = 1;
    fake->cleanup_complete = 1;
}

static void make_plan(const uint8_t *topology, uint32_t topology_len)
{
    memset(&g_plan, 0, sizeof(g_plan));
    memcpy(g_plan.boot_session, session, YUDI_IRS_SESSION_BYTES);
    g_plan.domain = 0;
    g_plan.drv = YUDI_RSC_DRV_APPS;
    g_plan.tcs = 1;
    g_plan.topology_revision = 41;
    g_plan.cmd_db_revision = 9;
    g_plan.topology_snapshot = topology;
    g_plan.topology_bytes = topology_len;
    g_plan.cmd_db_snapshot = cmd_db_bytes;
    g_plan.cmd_db_bytes = sizeof(cmd_db_bytes);
    g_plan.software_ledger_generation = 77;
    g_plan.command_count = 2;
    g_plan.commands[0].tcs = 1;
    g_plan.commands[0].slot = 0;
    g_plan.commands[0].msgid = 0x10108;
    g_plan.commands[0].address = 0x12e00;
    g_plan.commands[0].data = 0x180;
    g_plan.commands[1].tcs = 1;
    g_plan.commands[1].slot = 0;
    g_plan.commands[1].msgid = 0x10108;
    g_plan.commands[1].address = 0x12e08;
    g_plan.commands[1].data = 3;
}

static void attach_provider(YudiIccReleaseSource *source)
{
    YudiIccReleaseSnapshotOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = provider_snapshot;
    ops.ctx = NULL;
    assert(yudi_irs_attach_snapshot_source(source, &ops) == YUDI_IRS_OK);
}

static void begin_with_provider(YudiIccReleaseSource *source)
{
    memset(source, 0, sizeof(*source));
    assert(yudi_irs_begin(source) == YUDI_IRS_OK);
    attach_provider(source);
}

static void setup_source(YudiIccReleaseSource *source)
{
    begin_with_provider(source);
    make_plan(topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(source) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(source, 100, 77, 77) == YUDI_IRS_OK);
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

static void test_digest_vectors(void)
{
    static const uint8_t empty_digest[YUDI_IRS_HASH_BYTES] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55,
    };
    static const uint8_t abc_digest[YUDI_IRS_HASH_BYTES] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad,
    };
    uint8_t out[YUDI_IRS_HASH_BYTES];
    assert(yudi_irs_digest("", 0, out) == YUDI_IRS_OK);
    assert(memcmp(out, empty_digest, sizeof(out)) == 0);
    assert(yudi_irs_digest("abc", 3, out) == YUDI_IRS_OK);
    assert(memcmp(out, abc_digest, sizeof(out)) == 0);
    assert(yudi_irs_digest(NULL, 4, out) == YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_digest("abc", 3, NULL) == YUDI_IRS_ERR_INPUT);
}

static void test_begin(void)
{
    YudiIccReleaseSource first, second;
    YudiIccReleaseDiagnostics a, b;
    assert(yudi_irs_begin(NULL) == YUDI_IRS_ERR_INPUT);
    memset(&first, 0, sizeof(first));
    assert(yudi_irs_begin(&first) == YUDI_IRS_OK);
    assert(first.magic == YUDI_IRS_MAGIC && first.initialized == 1);
    assert(yudi_irs_begin(&first) == YUDI_IRS_ERR_STATE);
    memset(&second, 0, sizeof(second));
    assert(yudi_irs_begin(&second) == YUDI_IRS_OK);
    diagnostics(&first, &a);
    diagnostics(&second, &b);
    assert(a.boot_session_generation != 0 && b.boot_session_generation != 0);
    assert(a.boot_session_generation != b.boot_session_generation);
    /* A forged handle with the right slot but the wrong cookie is rejected. */
    first.cookie ^= 1u;
    assert(yudi_irs_install_plan(&first) == YUDI_IRS_ERR_STATE);
}

static void test_install_provider_and_plan(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseSnapshotOps ops;
    YudiIccReleaseDiagnostics d;
    uint8_t zeros[16] = {0};
    uint8_t zero_hash[YUDI_IRS_HASH_BYTES] = {0};
    uint8_t other_topology[16];
    uint8_t expect_topology[YUDI_IRS_HASH_BYTES];
    uint8_t expect_cmd_db[YUDI_IRS_HASH_BYTES];

    memset(&source, 0, sizeof(source));
    assert(yudi_irs_begin(&source) == YUDI_IRS_OK);
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_SOURCE);
    diagnostics(&source, &d);
    assert(d.rejected_caller_sources == 1);

    memset(&ops, 0, sizeof(ops));
    ops.snapshot = provider_snapshot;
    assert(yudi_irs_attach_snapshot_source(&source, NULL) ==
           YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_attach_snapshot_source(&source, &ops) == YUDI_IRS_OK);
    assert(yudi_irs_attach_snapshot_source(&source, &ops) ==
           YUDI_IRS_ERR_STATE);

    make_plan(topology_bytes, sizeof(topology_bytes));
    g_provider_rc = -1;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_SOURCE);
    g_provider_rc = 0;

    /* TCS must be concrete and in range. ANY and 7 are rejected even when the
     * commands agree with the bad TCS value. */
    g_plan.tcs = YUDI_IL_TCS_ANY;
    g_plan.commands[0].tcs = g_plan.tcs;
    g_plan.commands[1].tcs = g_plan.tcs;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    g_plan.tcs = 7;
    g_plan.commands[0].tcs = g_plan.tcs;
    g_plan.commands[1].tcs = g_plan.tcs;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    /* Only the apps DRV is supported by this collector. */
    g_plan.drv = 9;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    /* The collector only accepts the apps RSC domain. */
    g_plan.domain = 1;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));

    g_plan.topology_revision = 0;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    memset(g_plan.boot_session, 0, YUDI_IRS_SESSION_BYTES);
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.cmd_db_revision = 0;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.software_ledger_generation = 0;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));

    g_plan.command_count = 0;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.topology_snapshot = NULL;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.topology_bytes = 0;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(zeros, sizeof(zeros));
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.cmd_db_snapshot = NULL;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.cmd_db_snapshot = zeros;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));

    g_plan.commands[0].tcs = 2;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));
    g_plan.commands[0].msgid = 0;
    g_plan.commands[0].address = 0;
    g_plan.commands[0].data = 0;
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_TOPOLOGY);
    make_plan(topology_bytes, sizeof(topology_bytes));

    assert(yudi_irs_install_plan(&source) == YUDI_IRS_OK);
    diagnostics(&source, &d);
    assert(d.plan_installed == 1 && d.tcs == 1);
    assert(d.drv == YUDI_RSC_DRV_APPS);
    assert(d.topology_revision == 41 && d.cmd_db_revision == 9);
    assert(yudi_irs_digest(topology_bytes, sizeof(topology_bytes),
                           expect_topology) == YUDI_IRS_OK);
    assert(yudi_irs_digest(cmd_db_bytes, sizeof(cmd_db_bytes),
                           expect_cmd_db) == YUDI_IRS_OK);
    assert(memcmp(d.topology_hash, expect_topology,
                  sizeof(expect_topology)) == 0);
    assert(memcmp(d.cmd_db_hash, expect_cmd_db, sizeof(expect_cmd_db)) == 0);
    assert(memcmp(d.plan_hash, zero_hash, sizeof(zero_hash)) != 0);
    assert(memcmp(d.topology_hash, zero_hash, sizeof(zero_hash)) != 0);
    assert(memcmp(d.cmd_db_hash, zero_hash, sizeof(zero_hash)) != 0);
    assert(d.authority_seal != 0);
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_STATE);

    memcpy(other_topology, topology_bytes, sizeof(other_topology));
    other_topology[0] ^= 0xffu;
    assert(yudi_irs_observe_read(&source, 5, 77, 77) == YUDI_IRS_OK);
    make_plan(other_topology, sizeof(other_topology));
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_ERR_STATE);
}

static void test_read_and_expected(void)
{
    YudiIccReleaseSource source, other;
    YudiIccReleaseExpected expected, copied;
    YudiIccReleaseDiagnostics d;

    begin_with_provider(&source);
    make_plan(topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_OK);
    assert(yudi_irs_expected(&source, &expected) == YUDI_IRS_ERR_STATE);
    assert(yudi_irs_observe_read(&source, 0, 77, 77) ==
           YUDI_IRS_ERR_SEQUENCE);
    assert(yudi_irs_observe_read(&source, 10, 0, 0) ==
           YUDI_IRS_ERR_GENERATION);
    assert(yudi_irs_observe_read(&source, 10, 77, 76) ==
           YUDI_IRS_ERR_GENERATION);
    assert(yudi_irs_observe_read(&source, 10, 78, 78) ==
           YUDI_IRS_ERR_GENERATION);
    assert(yudi_irs_observe_read(&source, 10, 77, 77) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(&source, 10, 77, 77) ==
           YUDI_IRS_ERR_SEQUENCE);
    assert(yudi_irs_observe_read(&source, 9, 77, 77) ==
           YUDI_IRS_ERR_SEQUENCE);
    assert(yudi_irs_observe_read(&source, 11, 77, 77) == YUDI_IRS_OK);

    assert(yudi_irs_expected(&source, &expected) == YUDI_IRS_OK);
    diagnostics(&source, &d);
    assert(expected.struct_version == YUDI_IRS_VERSION);
    assert(expected.minimum_read_sequence == 10);
    assert(expected.software_ledger_generation == 77);
    assert(expected.topology_revision == 41);
    assert(expected.cmd_db_revision == 9);
    assert(memcmp(expected.topology_hash, d.topology_hash,
                  YUDI_IRS_HASH_BYTES) == 0);
    assert(memcmp(expected.plan_hash, d.plan_hash, YUDI_IRS_HASH_BYTES) == 0);
    assert(expected.authority_seal != 0);
    assert(d.expected_emitted == 1);
    assert(yudi_irs_expected_validate(&source, &expected) == YUDI_IRS_OK);

    memset(&copied, 0, sizeof(copied));
    assert(yudi_irs_expected_validate(&source, &copied) ==
           YUDI_IRS_ERR_INPUT);
    copied = expected;
    copied.topology_hash[3] ^= 0x01u;
    assert(yudi_irs_expected_validate(&source, &copied) ==
           YUDI_IRS_ERR_SEAL);
    copied = expected;
    copied.authority_seal = 0;
    assert(yudi_irs_expected_validate(&source, &copied) ==
           YUDI_IRS_ERR_SEAL);

    memset(&other, 0, sizeof(other));
    assert(yudi_irs_begin(&other) == YUDI_IRS_OK);
    attach_provider(&other);
    make_plan(topology_bytes, sizeof(topology_bytes));
    memcpy(g_plan.boot_session, other_session, YUDI_IRS_SESSION_BYTES);
    assert(yudi_irs_install_plan(&other) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(&other, 10, 77, 77) == YUDI_IRS_OK);
    assert(yudi_irs_expected_validate(&other, &expected) ==
           YUDI_IRS_ERR_SESSION);
}

static void test_attach(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseTransportOps ops;
    FakeAdapter fake;

    memset(&source, 0, sizeof(source));
    assert(yudi_irs_attach_transport(&source, NULL) == YUDI_IRS_ERR_STATE);
    assert(yudi_irs_begin(&source) == YUDI_IRS_OK);
    assert(yudi_irs_attach_transport(&source, NULL) == YUDI_IRS_ERR_INPUT);
    fake_init(&fake);
    memset(&ops, 0, sizeof(ops));
    ops.backend = YUDI_IRS_BACKEND_REAL_RPMH;
    ops.execute = fake_execute;
    ops.ctx = &fake;
    assert(yudi_irs_attach_transport(&source, &ops) ==
           YUDI_IRS_ERR_UNSUPPORTED);
    ops.backend = YUDI_IRS_BACKEND_NONE;
    assert(yudi_irs_attach_transport(&source, &ops) == YUDI_IRS_ERR_INPUT);
    ops.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    ops.execute = NULL;
    assert(yudi_irs_attach_transport(&source, &ops) == YUDI_IRS_ERR_INPUT);
    attach_fake(&source, &fake);
    ops.execute = fake_execute;
    assert(yudi_irs_attach_transport(&source, &ops) == YUDI_IRS_ERR_STATE);
}

static void test_execute_preconditions(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            NULL) == YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_STATE);

    fake_init(&fake);
    attach_fake(&source, &fake);

    assert(yudi_irs_execute(&source, &runtime, NULL, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_INPUT);
    {
        YudiRscRegistrySnapshot zeroed;
        memset(&zeroed, 0, sizeof(zeroed));
        assert(yudi_irs_execute(&source, &runtime, &zeroed, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_WRITERS);
    }
    {
        YudiRscRegistrySnapshot partial = writers;
        partial.unregistered_known_writers = 1;
        assert(yudi_irs_execute(&source, &runtime, &partial, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_WRITERS);
        partial = writers;
        partial.writers[1].same_lock = 0;
        assert(yudi_irs_execute(&source, &runtime, &partial, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_WRITERS);
        partial = writers;
        partial.writers[2].registered = 0;
        assert(yudi_irs_execute(&source, &runtime, &partial, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_WRITERS);
        partial = writers;
        partial.writers[2].drv = 0;
        assert(yudi_irs_execute(&source, &runtime, &partial, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_WRITERS);
    }
    assert(fake.calls == 0);

    {
        YudiIccRuntime bad = runtime;
        bad.initialized = 0;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.state = YUDI_IL_LEASE_RETAINED;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.lease_id = 0;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.owner_id = 0;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.tcs = 2;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.drv = 0;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        memcpy(bad.session, other_session, sizeof(bad.session));
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.software_generation = 76;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.transaction_hash = 0;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.transaction_hash ^= 1u;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.expires_at = UINT64_MAX;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
        bad = runtime;
        bad.tcs_blocked[bad.tcs] = 1;
        assert(yudi_irs_execute(&source, &bad, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_RUNTIME);
    }
    assert(yudi_irs_execute(&source, &runtime, &writers, 0, 1000,
                            &binding) == YUDI_IRS_ERR_RUNTIME);
    assert(yudi_irs_execute(&source, &runtime, &writers, 10000, 1000,
                            &binding) == YUDI_IRS_ERR_RUNTIME);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 0,
                            &binding) == YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000,
                            YUDI_IRS_MAX_TIMEOUT_US + 1,
                            &binding) == YUDI_IRS_ERR_INPUT);
    assert(fake.calls == 0);
}

static void test_complete_fake_is_not_ready(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding, tampered;
    YudiIccReleaseDiagnostics d;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    attach_fake(&source, &fake);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(fake.calls == 1 && fake.saw_plan_hash);
    assert(binding.struct_version == YUDI_IRS_VERSION);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_COMPLETE);
    assert(binding.ddr_state == YUDI_IRS_DDR_COMPLETE);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_COMPLETE);
    assert(binding.retained == 0 && binding.partial_seen == 0);
    assert(binding.generation_before == 77 && binding.generation_after == 77);
    assert(binding.lease_id == 0x1234 && binding.owner_id == 7);
    assert(binding.lease_state == YUDI_IL_LEASE_HELD);
    assert(binding.tcs == 1 && binding.drv == YUDI_RSC_DRV_APPS);
    assert(binding.read_sequence == 100);
    assert(binding.writer_registry_verified == 1);
    assert(binding.same_drv_unregistered_writers == 0);
    assert(binding.other_writers_state == YUDI_IRS_OTHER_WRITERS_PRESENT);
    assert(binding.global_owner == 0 && binding.cross_voter_order == 0);
    assert(binding.authenticated == 0 && binding.host_only == 1);
    assert(binding.binding_seal != 0);
    assert(yudi_irs_binding_validate(&source, &binding) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
    diagnostics(&source, &d);
    assert(d.release_authorized == 0 && d.binding_emitted == 1);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &tampered) == YUDI_IRS_ERR_STATE);
    assert(fake.calls == 1);

    memset(&tampered, 0, sizeof(tampered));
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_INPUT);
    tampered = binding;
    tampered.binding_seal = 0;
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    /* The previous blocker: flipping the public authorization fields and
     * keeping the seal must not validate or authorize. */
    tampered = binding;
    tampered.authenticated = 1;
    tampered.host_only = 0;
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    assert(yudi_irs_release_ready(&source, &tampered) == 0);
    tampered = binding;
    tampered.plan_hash[7] ^= 0x40u;
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    assert(yudi_irs_release_ready(&source, &tampered) == 0);
}

static void test_rejected_is_clean_and_final(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.rc = -3;
    fake.submission = YUDI_IRS_SUBMISSION_NOT_SUBMITTED;
    fake.complete = 0;
    fake.cleanup_complete = 0;
    fake.transport_rc = -3;
    fake.force_zero_generation = 1;
    attach_fake(&source, &fake);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(binding.ddr_state == YUDI_IRS_DDR_REJECTED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_NOT_RUN);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_NOT_RUN);
    assert(binding.retained == 0 && binding.partial_seen == 0);
    assert(yudi_irs_binding_validate(&source, &binding) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_STATE);
    assert(fake.calls == 1);
}

static void test_partial_retained_blocks_new_source(void)
{
    YudiIccReleaseSource first, second;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime, second_runtime;
    YudiIccReleaseBinding binding;
    YudiIccReleaseDiagnostics d;
    FakeAdapter fake, fake_second;

    setup_source(&first);
    make_writers(&first, &writers);
    make_runtime(&first, 0x1234, &runtime);
    fake_init(&fake);
    fake.complete = 0;
    fake.cleanup_complete = 0;
    attach_fake(&first, &fake);

    assert(yudi_irs_execute(&first, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.retained == 1 && binding.partial_seen == 1);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_PARTIAL);
    assert(binding.ddr_state == YUDI_IRS_DDR_UNKNOWN);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_RETAINED);
    assert(runtime.tcs_blocked[runtime.tcs] == 1);
    diagnostics(&first, &d);
    assert(d.tcs_blocked == 1 && d.retained == 1);
    assert(yudi_irs_execute(&first, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(fake.calls == 1);

    /* A new source with a new runtime and lease for the same TCS must not be
     * able to retry after the retained outcome. */
    setup_source(&second);
    make_runtime(&second, 0x5678, &second_runtime);
    fake_init(&fake_second);
    attach_fake(&second, &fake_second);
    assert(yudi_irs_execute(&second, &second_runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RUNTIME);
    assert(fake_second.calls == 0);
    assert(fake.calls == 1);
}

static void test_cleanup_failure(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.cleanup_complete = 0;
    fake.cleanup_rc = -9;
    attach_fake(&source, &fake);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.retained == 1 && binding.partial_seen == 0);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_FAILED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_RETAINED);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
}

static void test_unknown_result(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    memset(&fake, 0, sizeof(fake)); /* submission stays UNKNOWN */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_UNKNOWN);
    assert(binding.retained == 1);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
}

static void test_contradiction(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.submission = YUDI_IRS_SUBMISSION_NOT_SUBMITTED;
    fake.complete = 1; /* contradiction: claims complete after no submission */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_UNKNOWN);
    assert(binding.retained == 1);
}

static void test_adapter_failure_claim(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.rc = -1; /* adapter failed but claims complete */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.retained == 1);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
}

static void test_generation_change(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.generation_delta = 1;
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.retained == 1);
    assert(binding.generation_changed == 1);
    assert(binding.generation_after == 78);
    assert(binding.ddr_state != YUDI_IRS_DDR_COMPLETE);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
}

static void test_cross_source_binding(void)
{
    YudiIccReleaseSource first, second;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&first);
    make_writers(&first, &writers);
    make_runtime(&first, 0x1234, &runtime);
    fake_init(&fake);
    attach_fake(&first, &fake);
    assert(yudi_irs_execute(&first, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(yudi_irs_binding_validate(&first, &binding) == YUDI_IRS_OK);

    memset(&second, 0, sizeof(second));
    assert(yudi_irs_begin(&second) == YUDI_IRS_OK);
    assert(yudi_irs_binding_validate(&second, &binding) != YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&second, &binding) == 0);
}

static void dummy_lock(void *ctx) { (void)ctx; }
static void dummy_unlock(void *ctx) { (void)ctx; }
static unsigned dummy_have_lock(void *ctx) { (void)ctx; return 0; }

static void test_production_lease_unreachable(void)
{
    YudiIccRuntime runtime;
    YudiIccRuntimeOps ops;
    YudiIccLeaseAcquire acquire;
    memset(&ops, 0, sizeof(ops));
    ops.lock = dummy_lock;
    ops.unlock = dummy_unlock;
    ops.have_lock = dummy_have_lock;
    assert(yudi_il_runtime_init(&runtime,
                                YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE,
                                YUDI_RSC_LOCK_DOMAIN_APPS,
                                YUDI_RSC_DRV_APPS, &ops) == YUDI_IL_OK);
    memset(&acquire, 0, sizeof(acquire));
    memcpy(acquire.session, session, YUDI_IRS_SESSION_BYTES);
    acquire.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    acquire.drv = YUDI_RSC_DRV_APPS;
    acquire.owner_id = 1;
    acquire.software_generation = 77;
    acquire.transaction_hash = 0x1234;
    acquire.tcs = 1;
    acquire.now = 0;
    acquire.expires_at = 100;
    /* Production still refuses the ICC purpose; this module cannot bypass it. */
    assert(yudi_il_runtime_acquire(&runtime, &acquire) ==
           YUDI_IL_ERR_UNSUPPORTED_TRANSPORT);
}

static void test_transaction_binding(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    uint64_t transaction;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    attach_fake(&source, &fake);

    assert(yudi_irs_transaction_hash(&source, 0, &transaction) ==
           YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_transaction_hash(&source, 0x9999, &transaction) ==
           YUDI_IRS_OK);
    assert(transaction != runtime.transaction_hash);
    runtime.transaction_hash = transaction;
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RUNTIME);
    assert(fake.calls == 0);
    make_runtime(&source, 0x9999, &runtime);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(fake.calls == 1);
}

/* Step 4: duplicate provider/transport attachments must be rejected and the
 * first attached provider/transport must remain the only one used. */
static void test_step4_duplicate_provider_and_transport_rejected(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseSnapshotOps provider_two;
    YudiIccReleaseTransportOps transport_two;
    YudiIccReleaseDiagnostics d;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter first, second;

    memset(&source, 0, sizeof(source));
    assert(yudi_irs_begin(&source) == YUDI_IRS_OK);
    attach_provider(&source);
    memset(&provider_two, 0, sizeof(provider_two));
    provider_two.snapshot = other_provider;
    g_other_provider_calls = 0;
    assert(yudi_irs_attach_snapshot_source(&source, &provider_two) ==
           YUDI_IRS_ERR_STATE);
    assert(g_other_provider_calls == 0);

    make_plan(topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(&source) == YUDI_IRS_OK);
    assert(g_other_provider_calls == 0);
    assert(yudi_irs_observe_read(&source, 100, 77, 77) == YUDI_IRS_OK);
    diagnostics(&source, &d);
    assert(d.provider_calls == 1);

    fake_init(&first);
    fake_init(&second);
    attach_fake(&source, &first);
    memset(&transport_two, 0, sizeof(transport_two));
    transport_two.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    transport_two.adapter_id = "host-fake-two";
    transport_two.execute = fake_execute;
    transport_two.ctx = &second;
    assert(yudi_irs_attach_transport(&source, &transport_two) ==
           YUDI_IRS_ERR_STATE);

    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(first.calls == 1);
    assert(second.calls == 0);
}

/* Step 4: commit_report not submitted (no real transport) must never become
 * COMPLETE; a zero transport_rc is a contradiction and stays retained/UNKNOWN. */
static void test_step4_commit_not_submitted_never_complete(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    fake.submission = YUDI_IRS_SUBMISSION_NOT_SUBMITTED;
    fake.complete = 0;
    fake.cleanup_complete = 0;
    fake.transport_rc = 0; /* contradiction: no submit but rc==0 */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_UNKNOWN);
    assert(binding.ddr_state == YUDI_IRS_DDR_UNKNOWN);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_UNKNOWN);
    assert(binding.transport_state != YUDI_IRS_TRANSPORT_COMPLETE);
    assert(binding.ddr_state != YUDI_IRS_DDR_COMPLETE);
    assert(binding.retained == 1);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
}

/* Step 4: writer drv mismatch is rejected before the adapter runs; a clean
 * writer census with zero unregistered/unknown writers is still PRESENT, not
 * NO_OTHER_WRITERS. */
static void test_step4_writer_drv_and_other_writers_fail_closed(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&source, &writers);
    make_runtime(&source, 0x1234, &runtime);
    fake_init(&fake);
    attach_fake(&source, &fake);
    writers.writers[1].drv = 1; /* plan/runtime drv is YUDI_RSC_DRV_APPS (2) */
    assert(writers.writers[1].drv != runtime.drv);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_WRITERS);
    assert(fake.calls == 0);
    assert(binding.writer_registry_verified == 0);
    assert(binding.transport_state != YUDI_IRS_TRANSPORT_COMPLETE);

    {
        YudiIccReleaseSource clean;
        setup_source(&clean);
        make_writers(&clean, &writers);
        make_runtime(&clean, 0x1234, &runtime);
        fake_init(&fake);
        attach_fake(&clean, &fake);
        assert(writers.unregistered_known_writers == 0);
        assert(yudi_irs_execute(&clean, &runtime, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_OK);
        assert(binding.same_drv_unregistered_writers == 0);
        assert(binding.other_writers_state != YUDI_IRS_OTHER_WRITERS_NONE);
        assert(binding.other_writers_state == YUDI_IRS_OTHER_WRITERS_PRESENT);
        assert(yudi_irs_release_ready(&clean, &binding) == 0);
    }
}

typedef void (*TestFn)(void);

/* Each case runs in a child so boot-lifetime module state (slots, retained
 * TCS quarantine) cannot leak into the next case. */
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
    failed += run_test("digest-vectors", test_digest_vectors);
    failed += run_test("begin", test_begin);
    failed += run_test("install-provider-and-plan",
                       test_install_provider_and_plan);
    failed += run_test("read-and-expected", test_read_and_expected);
    failed += run_test("attach", test_attach);
    failed += run_test("execute-preconditions", test_execute_preconditions);
    failed += run_test("complete-fake-not-ready",
                       test_complete_fake_is_not_ready);
    failed += run_test("rejected-clean-final",
                       test_rejected_is_clean_and_final);
    failed += run_test("partial-retained-blocks-new-source",
                       test_partial_retained_blocks_new_source);
    failed += run_test("cleanup-failure", test_cleanup_failure);
    failed += run_test("unknown-result", test_unknown_result);
    failed += run_test("contradiction", test_contradiction);
    failed += run_test("adapter-failure-claim", test_adapter_failure_claim);
    failed += run_test("generation-change", test_generation_change);
    failed += run_test("cross-source-binding", test_cross_source_binding);
    failed += run_test("production-lease-unreachable",
                       test_production_lease_unreachable);
    failed += run_test("transaction-binding", test_transaction_binding);
    failed += run_test("step4-duplicate-provider-transport",
                       test_step4_duplicate_provider_and_transport_rejected);
    failed += run_test("step4-commit-not-submitted",
                       test_step4_commit_not_submitted_never_complete);
    failed += run_test("step4-writer-drv-other-writers",
                       test_step4_writer_drv_and_other_writers_fail_closed);
    if (failed) {
        fprintf(stderr, "icc release-source host negative tests: %d FAILED\n",
                failed);
        return 1;
    }
    printf("icc release-source host negative tests: PASS\n");
    return 0;
}
