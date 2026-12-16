/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Host negative tests for the ICC/transport release-source binding.
 *
 * These tests prove provenance and fail-closed behaviour only.  A passing
 * fake-adapter run is HOST evidence; it never authenticates a real transport
 * and never makes a release ready.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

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

static void make_plan(YudiIccReleasePlanSource *plan, const uint8_t *topology,
                      uint32_t topology_len)
{
    memset(plan, 0, sizeof(*plan));
    plan->source_kind = YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT;
    plan->domain = 0;
    plan->drv = YUDI_RSC_DRV_APPS;
    plan->tcs = 1;
    plan->topology_revision = 41;
    plan->cmd_db_revision = 9;
    plan->topology_snapshot = topology;
    plan->topology_bytes = topology_len;
    plan->cmd_db_snapshot = cmd_db_bytes;
    plan->cmd_db_bytes = sizeof(cmd_db_bytes);
    plan->software_ledger_generation = 77;
    plan->command_count = 2;
    plan->commands[0].tcs = 1;
    plan->commands[0].slot = 0;
    plan->commands[0].msgid = 0x10108;
    plan->commands[0].address = 0x12e00;
    plan->commands[0].data = 0x180;
    plan->commands[1].tcs = 1;
    plan->commands[1].slot = 0;
    plan->commands[1].msgid = 0x10108;
    plan->commands[1].address = 0x12e08;
    plan->commands[1].data = 3;
}

static void setup_source(YudiIccReleaseSource *source)
{
    YudiIccReleasePlanSource plan;
    memset(source, 0, sizeof(*source));
    assert(yudi_irs_begin(source, session) == YUDI_IRS_OK);
    make_plan(&plan, topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(source, &plan) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(source, 100, 77, 77) == YUDI_IRS_OK);
}

static void make_writers(YudiRscRegistrySnapshot *writers)
{
    memset(writers, 0, sizeof(*writers));
    writers->init_state = YUDI_RSC_RUNTIME_READY;
    writers->unregistered_known_writers = 0;
    for (unsigned i = 0; i < 3; ++i) {
        writers->writers[i].registered = 1;
        writers->writers[i].same_lock = 1;
        writers->writers[i].drv = YUDI_RSC_DRV_APPS;
    }
}

static void make_runtime(const YudiIccReleaseSource *source,
                         YudiIccRuntime *runtime)
{
    memset(runtime, 0, sizeof(*runtime));
    runtime->initialized = 1;
    runtime->purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    runtime->lock_domain = YUDI_RSC_LOCK_DOMAIN_APPS;
    runtime->drv = source->drv;
    runtime->state = YUDI_IL_LEASE_HELD;
    runtime->lease_id = 0x1234;
    runtime->owner_id = 7;
    runtime->tcs = source->tcs;
    memcpy(runtime->session, source->boot_session, YUDI_IRS_SESSION_BYTES);
    runtime->software_generation = source->software_ledger_generation;
    runtime->transaction_hash = 0x99;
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
    assert(yudi_irs_begin(NULL, session) == YUDI_IRS_ERR_INPUT);
    memset(&first, 0, sizeof(first));
    assert(yudi_irs_begin(&first, NULL) == YUDI_IRS_ERR_INPUT);
    {
        uint8_t zero[YUDI_IRS_SESSION_BYTES] = {0};
        assert(yudi_irs_begin(&first, zero) == YUDI_IRS_ERR_SESSION);
    }
    assert(yudi_irs_begin(&first, session) == YUDI_IRS_OK);
    assert(first.boot_session_generation != 0);
    assert(yudi_irs_begin(&first, session) == YUDI_IRS_ERR_STATE);
    memset(&second, 0, sizeof(second));
    assert(yudi_irs_begin(&second, session) == YUDI_IRS_OK);
    assert(second.boot_session_generation != first.boot_session_generation);
}

static void test_install_rejects(void)
{
    YudiIccReleaseSource source;
    YudiIccReleasePlanSource plan;
    uint8_t zeros[16] = {0};
    uint8_t zero_hash[YUDI_IRS_HASH_BYTES] = {0};
    uint8_t other_topology[16];

    memset(&source, 0, sizeof(source));
    make_plan(&plan, topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_STATE);

    assert(yudi_irs_begin(&source, session) == YUDI_IRS_OK);
    plan.source_kind = YUDI_IRS_SOURCE_CALLER_COPY;
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_SOURCE);
    assert(source.rejected_caller_sources == 1);

    plan.source_kind = YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT;
    plan.topology_snapshot = zeros;
    assert(yudi_irs_install_plan(&source, &plan) != YUDI_IRS_OK);
    plan.topology_snapshot = topology_bytes;
    plan.topology_bytes = 0;
    assert(yudi_irs_install_plan(&source, &plan) != YUDI_IRS_OK);
    plan.topology_bytes = sizeof(topology_bytes);
    plan.topology_revision = 0;
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_TOPOLOGY);
    plan.topology_revision = 41;
    plan.command_count = 0;
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_INPUT);
    plan.command_count = 2;
    plan.commands[0].tcs = 2;
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_INPUT);
    plan.commands[0].tcs = 1;
    plan.commands[0].msgid = 0;
    plan.commands[0].address = 0;
    plan.commands[0].data = 0;
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_INPUT);
    make_plan(&plan, topology_bytes, sizeof(topology_bytes));

    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_OK);
    {
        uint8_t topology_hash[YUDI_IRS_HASH_BYTES];
        uint8_t cmd_db_hash[YUDI_IRS_HASH_BYTES];
        assert(yudi_irs_digest(topology_bytes, sizeof(topology_bytes),
                               topology_hash) == YUDI_IRS_OK);
        assert(yudi_irs_digest(cmd_db_bytes, sizeof(cmd_db_bytes),
                               cmd_db_hash) == YUDI_IRS_OK);
        assert(memcmp(source.topology_hash, topology_hash,
                      sizeof(topology_hash)) == 0);
        assert(memcmp(source.cmd_db_hash, cmd_db_hash,
                      sizeof(cmd_db_hash)) == 0);
        assert(memcmp(source.topology_hash, zero_hash,
                      sizeof(zero_hash)) != 0);
        assert(memcmp(source.cmd_db_hash, zero_hash, sizeof(zero_hash)) != 0);
        assert(memcmp(source.plan_hash, zero_hash, sizeof(zero_hash)) != 0);
    }

    memcpy(other_topology, topology_bytes, sizeof(other_topology));
    other_topology[0] ^= 0xffu;
    make_plan(&plan, other_topology, sizeof(other_topology));
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_OK);
    {
        uint8_t old_hash[YUDI_IRS_HASH_BYTES];
        assert(yudi_irs_digest(topology_bytes, sizeof(topology_bytes),
                               old_hash) == YUDI_IRS_OK);
        assert(memcmp(source.topology_hash, old_hash, sizeof(old_hash)) != 0);
    }

    assert(yudi_irs_observe_read(&source, 5, 77, 77) == YUDI_IRS_OK);
    make_plan(&plan, topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_ERR_STATE);
}

static void test_read_and_expected(void)
{
    YudiIccReleaseSource source, other;
    YudiIccReleasePlanSource plan;
    YudiIccReleaseExpected expected, copied;

    memset(&source, 0, sizeof(source));
    assert(yudi_irs_begin(&source, session) == YUDI_IRS_OK);
    make_plan(&plan, topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(&source, &plan) == YUDI_IRS_OK);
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
    assert(expected.struct_version == YUDI_IRS_VERSION);
    assert(expected.minimum_read_sequence == 10);
    assert(expected.software_ledger_generation == 77);
    assert(expected.topology_revision == 41);
    assert(expected.cmd_db_revision == 9);
    assert(memcmp(expected.topology_hash, source.topology_hash,
                  YUDI_IRS_HASH_BYTES) == 0);
    assert(memcmp(expected.plan_hash, source.plan_hash,
                  YUDI_IRS_HASH_BYTES) == 0);
    assert(expected.authority_seal != 0);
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
    assert(yudi_irs_begin(&other, session) == YUDI_IRS_OK);
    make_plan(&plan, topology_bytes, sizeof(topology_bytes));
    assert(yudi_irs_install_plan(&other, &plan) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(&other, 10, 77, 77) == YUDI_IRS_OK);
    assert(yudi_irs_expected_validate(&other, &expected) != YUDI_IRS_OK);
}

static void test_attach(void)
{
    YudiIccReleaseSource source;
    YudiIccReleaseTransportOps ops;
    FakeAdapter fake;

    memset(&source, 0, sizeof(source));
    assert(yudi_irs_attach_transport(&source, NULL) == YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_begin(&source, session) == YUDI_IRS_OK);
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
    make_writers(&writers);
    make_runtime(&source, &runtime);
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
        bad.expires_at = UINT64_MAX;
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
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&writers);
    make_runtime(&source, &runtime);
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
    tampered = binding;
    tampered.authenticated = 1;
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    tampered = binding;
    tampered.plan_hash[7] ^= 0x40u;
    assert(yudi_irs_binding_validate(&source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    tampered = binding;
    tampered.transport_state = YUDI_IRS_TRANSPORT_COMPLETE;
    tampered.retained = 0;
    tampered.cleanup_state = YUDI_IRS_CLEANUP_COMPLETE;
    assert(yudi_irs_binding_validate(&source, &tampered) == YUDI_IRS_OK);
    tampered.authenticated = 1;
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
    make_writers(&writers);
    make_runtime(&source, &runtime);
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

static void test_partial_and_retained(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&writers);
    make_runtime(&source, &runtime);
    fake_init(&fake);
    fake.complete = 0;
    fake.cleanup_complete = 0;
    attach_fake(&source, &fake);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.retained == 1);
    assert(binding.partial_seen == 1);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_PARTIAL);
    assert(binding.ddr_state == YUDI_IRS_DDR_UNKNOWN);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_RETAINED);
    assert(yudi_irs_binding_validate(&source, &binding) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
    assert(source.tcs_blocked == 1);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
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
    make_writers(&writers);
    make_runtime(&source, &runtime);
    fake_init(&fake);
    fake.cleanup_complete = 0;
    fake.cleanup_rc = -9;
    attach_fake(&source, &fake);

    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.retained == 1);
    assert(binding.partial_seen == 0);
    assert(binding.cleanup_state == YUDI_IRS_CLEANUP_FAILED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_RETAINED);
    assert(yudi_irs_release_ready(&source, &binding) == 0);
}

static void test_unknown_and_contradiction(void)
{
    YudiIccReleaseSource source;
    YudiRscRegistrySnapshot writers;
    YudiIccRuntime runtime;
    YudiIccReleaseBinding binding;
    FakeAdapter fake;

    setup_source(&source);
    make_writers(&writers);
    make_runtime(&source, &runtime);
    fake_init(&fake);
    memset(&fake, 0, sizeof(fake)); /* submission stays UNKNOWN */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_UNKNOWN);
    assert(binding.retained == 1);
    assert(yudi_irs_release_ready(&source, &binding) == 0);

    setup_source(&source);
    make_runtime(&source, &runtime);
    fake_init(&fake);
    fake.submission = YUDI_IRS_SUBMISSION_NOT_SUBMITTED;
    fake.complete = 1; /* contradiction: claims complete after no submission */
    attach_fake(&source, &fake);
    assert(yudi_irs_execute(&source, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_ERR_RETAINED);
    assert(binding.transport_state == YUDI_IRS_TRANSPORT_UNKNOWN);
    assert(binding.retained == 1);

    setup_source(&source);
    make_runtime(&source, &runtime);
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
    make_writers(&writers);
    make_runtime(&source, &runtime);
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
    make_writers(&writers);
    make_runtime(&first, &runtime);
    fake_init(&fake);
    attach_fake(&first, &fake);
    assert(yudi_irs_execute(&first, &runtime, &writers, 5000, 1000,
                            &binding) == YUDI_IRS_OK);
    assert(yudi_irs_binding_validate(&first, &binding) == YUDI_IRS_OK);

    memset(&second, 0, sizeof(second));
    assert(yudi_irs_begin(&second, session) == YUDI_IRS_OK);
    assert(yudi_irs_binding_validate(&second, &binding) != YUDI_IRS_OK);

    {
        YudiIccRuntime lease;
        make_runtime(&second, &lease);
        assert(yudi_irs_execute(&second, &lease, &writers, 5000, 1000,
                                &binding) == YUDI_IRS_ERR_STATE);
    }
}

int main(void)
{
    test_digest_vectors();
    test_begin();
    test_install_rejects();
    test_read_and_expected();
    test_attach();
    test_execute_preconditions();
    test_complete_fake_is_not_ready();
    test_rejected_is_clean_and_final();
    test_partial_and_retained();
    test_cleanup_failure();
    test_unknown_and_contradiction();
    test_generation_change();
    test_cross_source_binding();
    printf("icc release-source host negative tests: PASS\n");
    return 0;
}
