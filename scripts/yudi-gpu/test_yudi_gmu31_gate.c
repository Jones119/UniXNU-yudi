/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only tests for yudi_irs_revalidate(), the Phase 0 v7 §4.1 readiness
 * seam and the host CM3-pre-write gate. No device, no real MMIO, no CM3. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yudi_gmu31_gate.h"
#include "yudi_gmu31_gate_test.h"
#include "yudi_icc_release_source_test.h"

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

typedef struct {
    YudiIccReleaseSource source;
    YudiIccReleaseExpected expected;
    YudiIccReleaseBinding binding;
    YudiIccRuntime runtime;
    YudiRscRegistrySnapshot writers;
    FakeAdapter fake;
    int execute_rc;
} IccFixture;

static void make_plan_tcs(unsigned tcs)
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
    g_plan.commands[0] = (YudiIccLeaseCommand){
        tcs, 0, 0x10108, 0x12e00, 0x180
    };
    g_plan.commands[1] = (YudiIccLeaseCommand){
        tcs, 0, 0x10108, 0x12e08, 3
    };
}

static void make_plan(void)
{
    make_plan_tcs(1u);
}

static void begin_with_provider(YudiIccReleaseSource *source)
{
    YudiIccReleaseSnapshotOps ops;
    memset(source, 0, sizeof(*source));
    assert(yudi_irs_begin(source) == YUDI_IRS_OK);
    memset(&ops, 0, sizeof(ops));
    ops.snapshot = provider_snapshot;
    assert(yudi_irs_attach_snapshot_source(source, &ops) == YUDI_IRS_OK);
}

static void make_writers(IccFixture *fx)
{
    YudiIccReleaseDiagnostics d;
    assert(yudi_irs_diagnostics(&fx->source, &d) == YUDI_IRS_OK);
    memset(&fx->writers, 0, sizeof(fx->writers));
    fx->writers.init_state = YUDI_RSC_RUNTIME_READY;
    fx->writers.unregistered_known_writers = 0;
    for (unsigned i = 0; i < 3; ++i) {
        fx->writers.writers[i].registered = 1;
        fx->writers.writers[i].same_lock = 1;
        fx->writers.writers[i].drv = d.drv;
    }
}

static void make_runtime(IccFixture *fx, uint64_t lease_id)
{
    YudiIccReleaseDiagnostics d;
    uint64_t transaction;
    assert(yudi_irs_diagnostics(&fx->source, &d) == YUDI_IRS_OK);
    assert(yudi_irs_transaction_hash(&fx->source, lease_id, &transaction) ==
           YUDI_IRS_OK);
    memset(&fx->runtime, 0, sizeof(fx->runtime));
    fx->runtime.initialized = 1;
    fx->runtime.purpose = YUDI_IL_PURPOSE_ICC_TRANSPORT_EVIDENCE;
    fx->runtime.lock_domain = YUDI_RSC_LOCK_DOMAIN_APPS;
    fx->runtime.drv = d.drv;
    fx->runtime.state = YUDI_IL_LEASE_HELD;
    fx->runtime.lease_id = lease_id;
    fx->runtime.owner_id = 7;
    fx->runtime.tcs = d.tcs;
    memcpy(fx->runtime.session, session, YUDI_IRS_SESSION_BYTES);
    fx->runtime.software_generation = d.software_ledger_generation;
    fx->runtime.transaction_hash = transaction;
    fx->runtime.expires_at = 10000;
}

static void setup_fixture_tcs(IccFixture *fx, unsigned tcs,
                              uint64_t generation_delta)
{
    YudiIccReleaseTransportOps ops;
    memset(fx, 0, sizeof(*fx));
    begin_with_provider(&fx->source);
    make_plan_tcs(tcs);
    assert(yudi_irs_install_plan(&fx->source) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(&fx->source, 100, 77, 77) == YUDI_IRS_OK);
    assert(yudi_irs_expected(&fx->source, &fx->expected) == YUDI_IRS_OK);
    make_writers(fx);
    make_runtime(fx, 0x1234);
    fake_init(&fx->fake);
    fx->fake.generation_delta = generation_delta;
    memset(&ops, 0, sizeof(ops));
    ops.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    ops.adapter_id = "host-fake";
    ops.execute = fake_execute;
    ops.ctx = &fx->fake;
    assert(yudi_irs_attach_transport(&fx->source, &ops) == YUDI_IRS_OK);
    fx->execute_rc = yudi_irs_execute(&fx->source, &fx->runtime, &fx->writers,
                                      5000, 1000, &fx->binding);
    if (generation_delta == 0)
        assert(fx->execute_rc == YUDI_IRS_OK);
    else
        assert(fx->execute_rc == YUDI_IRS_ERR_RETAINED);
}

static void setup_fixture(IccFixture *fx, uint64_t generation_delta)
{
    setup_fixture_tcs(fx, 1u, generation_delta);
}

typedef struct {
    uint64_t next_seq[YUDI_GES_DIRECT_COUNT];
    uint64_t increment;
    int fail_direct_kind;
    int fail_firmware;
    int fail_memory;
    uint8_t mem_session[YUDI_GES_SESSION_BYTES];
    uint32_t mem_owned;
    uint32_t direct_mask[YUDI_GES_DIRECT_COUNT];
    uint32_t direct_expected[YUDI_GES_DIRECT_COUNT];
    uint32_t direct_observed[YUDI_GES_DIRECT_COUNT];
    YudiGmu31LocalSources sources;
    YudiGmu31LocalCollector collector;
    YudiGmu31LocalBinding binding;
    YudiGmuLocalRawEvidence raw;
    YudiGmuLocalEvidence evidence;
} LocalFixture;

static int local_direct(void *cookie, unsigned kind, YudiGesDirectRead *out)
{
    LocalFixture *lf = (LocalFixture *)cookie;
    if ((int)kind == lf->fail_direct_kind) return -1;
    memset(out, 0, sizeof(*out));
    out->mask = lf->direct_mask[kind];
    out->expected = lf->direct_expected[kind];
    out->observed = lf->direct_observed[kind];
    out->read_sequence = lf->next_seq[kind];
    lf->next_seq[kind] += lf->increment;
    return 0;
}

static int local_firmware(void *cookie, YudiGesFirmware *out)
{
    LocalFixture *lf = (LocalFixture *)cookie;
    if (lf->fail_firmware) return -1;
    out->payload_blocks = YUDI_GES_FW_PAYLOAD_BLOCKS;
    out->payload_bytes = YUDI_GES_FW_PAYLOAD_BYTES;
    out->prealloc_blocks = YUDI_GES_FW_PREALLOC_BLOCKS;
    out->barrier_done = 1;
    return 0;
}

static int local_memory(void *cookie, YudiGesMemory *out)
{
    LocalFixture *lf = (LocalFixture *)cookie;
    if (lf->fail_memory) return -1;
    memcpy(out->boot_session, lf->mem_session, YUDI_GES_SESSION_BYTES);
    out->owned = lf->mem_owned;
    return 0;
}

static uint32_t direct_state_value(const YudiGesDirectRead *d)
{
    if (!d->mask || (d->expected & ~d->mask)) {
        return YUDI_GMU_EVIDENCE_UNKNOWN;
    }
    return ((d->observed & d->mask) == (d->expected & d->mask))
               ? YUDI_GMU_EVIDENCE_VERIFIED
               : YUDI_GMU_EVIDENCE_UNKNOWN;
}

static void local_fill_evidence(LocalFixture *lf)
{
    memset(&lf->evidence, 0, sizeof(lf->evidence));
    lf->evidence.struct_version = YUDI_GMU31_LOCAL_EVIDENCE_VERSION;
    lf->evidence.struct_size = (uint32_t)sizeof(lf->evidence);
    lf->evidence.pdc_aop_state =
        direct_state_value(&lf->raw.direct[YUDI_GES_DIRECT_PDC_AOP]);
    lf->evidence.gbif_halt_state =
        direct_state_value(&lf->raw.direct[YUDI_GES_DIRECT_GBIF_HALT]);
    lf->evidence.clock_reset_state =
        direct_state_value(&lf->raw.direct[YUDI_GES_DIRECT_CLOCK_RESET]);
    lf->evidence.smmu_state =
        direct_state_value(&lf->raw.direct[YUDI_GES_DIRECT_SMMU]);
    lf->evidence.firmware_prealloc_state =
        YUDI_GMU_EVIDENCE_VERIFIED;
    lf->evidence.memory_session_state =
        (lf->raw.memory.owned == 1u &&
         memcmp(lf->raw.memory.boot_session, lf->mem_session,
                YUDI_GES_SESSION_BYTES) == 0)
            ? YUDI_GMU_EVIDENCE_VERIFIED
            : YUDI_GMU_EVIDENCE_UNKNOWN;
    lf->evidence.memory_owned = lf->raw.memory.owned;
    memcpy(lf->evidence.memory_boot_session, lf->raw.memory.boot_session,
           YUDI_GES_SESSION_BYTES);
}

static void local_prepare(LocalFixture *lf, const uint8_t *mem_token)
{
    memset(lf, 0, sizeof(*lf));
    lf->increment = 1;
    lf->fail_direct_kind = -1;
    lf->mem_owned = 1;
    memcpy(lf->mem_session,
           mem_token ? mem_token : session, YUDI_GES_SESSION_BYTES);
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        /* Each kind has its own counter; bind reads them in kind order. */
        lf->next_seq[i] = 100u + i;
        lf->direct_mask[i] = 3u;
        lf->direct_expected[i] = 1u;
        lf->direct_observed[i] = 1u;
    }
    lf->sources.cookie = lf;
    lf->sources.direct_read = local_direct;
    lf->sources.firmware_report = local_firmware;
    lf->sources.memory_session = local_memory;
}

static void local_setup(LocalFixture *lf, const uint8_t *mem_token)
{
    local_prepare(lf, mem_token);
    assert(yudi_gmu31_local_collector_init(&lf->collector) == YUDI_GES_OK);
    assert(yudi_gmu31_local_bind(&lf->collector, &lf->sources, &lf->binding,
                                 &lf->raw) == YUDI_GES_OK);
    /* Fresh collection after bind starts above the bind baseline and is
     * strictly increasing across the four direct reads. */
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
        lf->next_seq[i] = lf->binding.local_baseline_sequence + 1u + i;
    local_fill_evidence(lf);
}

/* The gate must not reach real MMIO/CM3 in host tests. Link-time stubs make
 * that impossible even if a host binding were to pass every check. */
static unsigned g_start_stage31_calls;
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *d, const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *r)
{
    (void)d; (void)ops; (void)want; (void)ev; (void)poll_count;
    ++g_start_stage31_calls;
    if (r) {
        memset(r, 0, sizeof(*r));
        r->stage = YUDI_GMU_STAGE_PREREQUISITE;
        r->release_blocked = 1;
        r->release_reason = YUDI_GMU_BLOCK_TRANSPORT;
    }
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

static YudiIccReleaseBinding construct_clean(IccFixture *fx)
{
    YudiIccReleaseBinding fields = fields_clean();
    YudiIccReleaseBinding out;
    assert(yudi_irs_test_binding_construct(&fx->source, &fx->expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_binding_validate(&fx->source, &out) == YUDI_IRS_OK);
    return out;
}

static YudiGmu31GateRequest make_request(IccFixture *fx, LocalFixture *lf,
                                         const YudiIccReleaseBinding *binding)
{
    static YudiGmuDevice device;
    static YudiGmuOps ops;
    YudiGmu31GateRequest r;
    memset(&device, 0, sizeof(device));
    memset(&ops, 0, sizeof(ops));
    memset(&r, 0, sizeof(r));
    r.struct_version = YUDI_GMU31_GATE_VERSION;
    r.struct_size = (uint32_t)sizeof(r);
    r.icc_source = &fx->source;
    r.icc_expected = &fx->expected;
    r.icc_binding = binding ? binding : &fx->binding;
    r.icc_runtime = &fx->runtime;
    r.icc_writers = &fx->writers;
    r.now = 5000;
    r.gmu_local_collector = &lf->collector;
    r.gmu_local_sources = &lf->sources;
    r.gmu_local_binding = &lf->binding;
    r.gmu_local_raw = &lf->raw;
    r.gmu_local_evidence = &lf->evidence;
    r.icc_boot_source_id = &fx->source;
    r.gmu_memory_source_id = &lf->collector;
    r.device = &device;
    r.ops = &ops;
    r.poll_count = 10;
    return r;
}

/* ------------------------------------------------------------------ */
/* Individual cases (each runs in a forked child).                     */
/* ------------------------------------------------------------------ */

static void test_revalidate_basic(void)
{
    IccFixture fx;
    YudiIccReleaseExpected tampered;
    uint64_t saved;

    setup_fixture(&fx, 0);
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_OK);
    assert(yudi_irs_revalidate(NULL, &fx.expected, &fx.binding, &fx.runtime,
                               &fx.writers, 5000) == YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_revalidate(&fx.source, NULL, &fx.binding, &fx.runtime,
                               &fx.writers, 5000) == YUDI_IRS_ERR_INPUT);
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 10000) ==
           YUDI_IRS_ERR_RUNTIME);
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 0) ==
           YUDI_IRS_ERR_RUNTIME);

    tampered = fx.expected;
    tampered.plan_hash[0] ^= 0x5a;
    assert(yudi_irs_revalidate(&fx.source, &tampered, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_ERR_SEAL);

    fx.writers.unregistered_known_writers = 1;
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_ERR_WRITERS);
    fx.writers.unregistered_known_writers = 0;

    /* Provider re-read drift is caught against expected/binding. */
    saved = g_plan.software_ledger_generation;
    g_plan.software_ledger_generation = 78;
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_ERR_GENERATION);
    g_plan.software_ledger_generation = saved;
    saved = g_plan.topology_revision;
    g_plan.topology_revision = 42;
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_ERR_TOPOLOGY);
    g_plan.topology_revision = saved;
    memcpy(g_plan.boot_session, other_session, YUDI_IRS_SESSION_BYTES);
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_ERR_SESSION);
    memcpy(g_plan.boot_session, session, YUDI_IRS_SESSION_BYTES);
    g_provider_rc = -1;
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &fx.binding,
                               &fx.runtime, &fx.writers, 5000) ==
           YUDI_IRS_ERR_SOURCE);
    g_provider_rc = 0;
}

static void test_construct_and_reset_rules(void)
{
    IccFixture fx;
    YudiGmu31GateRequest keep;
    YudiIccReleaseBinding fields, out, tampered;
    YudiIccReleaseDiagnostics diag;

    setup_fixture(&fx, 0);

    /* Construct before execute must fail with STATE. */
    {
        IccFixture unexec;
        memset(&unexec, 0, sizeof(unexec));
        begin_with_provider(&unexec.source);
        make_plan();
        assert(yudi_irs_install_plan(&unexec.source) == YUDI_IRS_OK);
        assert(yudi_irs_observe_read(&unexec.source, 100, 77, 77) ==
               YUDI_IRS_OK);
        assert(yudi_irs_expected(&unexec.source, &unexec.expected) ==
               YUDI_IRS_OK);
        fields = fields_clean();
        assert(yudi_irs_test_binding_construct(&unexec.source,
                                               &unexec.expected, &fields,
                                               &out) == YUDI_IRS_ERR_STATE);
    }

    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&fx.source, &out) == 1u);
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &out, &fx.runtime,
                               &fx.writers, 5000) == YUDI_IRS_OK);
    tampered = out;
    tampered.binding_seal ^= 1u;
    assert(yudi_irs_binding_validate(&fx.source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    assert(yudi_irs_test_release_authorize(&fx.source, &tampered) ==
           YUDI_IRS_ERR_SEAL);
    assert(yudi_irs_test_release_reset(&fx.source) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&fx.source, &out) == 0u);

    /* fields cannot override identity/shared values. */
    fields = fields_clean();
    fields.lease_id = 0x9999;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) ==
           YUDI_IRS_ERR_SESSION);
    fields = fields_clean();
    fields.tcs = 2;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) ==
           YUDI_IRS_ERR_SESSION);
    fields = fields_clean();
    fields.command_count = 3;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) ==
           YUDI_IRS_ERR_SEAL);

    /* partial_seen without retained is contradictory. */
    fields = fields_clean();
    fields.transport_state = YUDI_IRS_TRANSPORT_PARTIAL;
    fields.ddr_state = YUDI_IRS_DDR_UNKNOWN;
    fields.cleanup_state = YUDI_IRS_CLEANUP_RETAINED;
    fields.partial_seen = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) ==
           YUDI_IRS_ERR_SEAL);

    /* deterministic pre-write tuple does not quarantine; retained=1 on it is
     * contradictory. */
    fields = fields_clean();
    fields.submission = YUDI_IRS_SUBMISSION_NOT_SUBMITTED;
    fields.transport_state = YUDI_IRS_TRANSPORT_NOT_RUN;
    fields.ddr_state = YUDI_IRS_DDR_REJECTED;
    fields.cleanup_state = YUDI_IRS_CLEANUP_NOT_RUN;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_diagnostics(&fx.source, &diag) == YUDI_IRS_OK);
    assert(diag.retained == 0u && diag.tcs_blocked == 0u);
    assert(yudi_irs_binding_validate(&fx.source, &out) == YUDI_IRS_OK);
    fields.retained = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) ==
           YUDI_IRS_ERR_SEAL);
    (void)keep;
}

static void test_constructed_retained_revalidate_skip(void)
{
    IccFixture fx;
    YudiIccReleaseBinding fields, out;
    YudiIccReleaseDiagnostics diag;

    setup_fixture(&fx, 0);
    fields = fields_clean();
    fields.transport_state = YUDI_IRS_TRANSPORT_PARTIAL;
    fields.ddr_state = YUDI_IRS_DDR_UNKNOWN;
    fields.cleanup_state = YUDI_IRS_CLEANUP_RETAINED;
    fields.partial_seen = 1;
    fields.retained = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_diagnostics(&fx.source, &diag) == YUDI_IRS_OK);
    assert(diag.retained == 1u && diag.tcs_blocked == 1u);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&fx.source, &out) == 1u);
    /* Synthetic retained binding skips live lease/writer checks only because
     * test_constructed==1 and the outcome is retained-class. */
    fx.runtime.state = YUDI_IL_LEASE_RELEASED;
    fx.writers.unregistered_known_writers = 1;
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &out, &fx.runtime,
                               &fx.writers, 5000) == YUDI_IRS_OK);

    /* Any real execute clears test_constructed; live checks then run. */
    assert(yudi_irs_execute(&fx.source, &fx.runtime, &fx.writers, 5000,
                            1000, &fx.binding) == YUDI_IRS_ERR_RETAINED);
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &out, &fx.runtime,
                               &fx.writers, 5000) == YUDI_IRS_ERR_WRITERS);
    fx.writers.unregistered_known_writers = 0;
    assert(yudi_irs_revalidate(&fx.source, &fx.expected, &out, &fx.runtime,
                               &fx.writers, 5000) == YUDI_IRS_ERR_RUNTIME);

    /* reset clears the readiness/marker, never the quarantine. */
    assert(yudi_irs_test_release_reset(&fx.source) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&fx.source, &out) == 0u);
    assert(yudi_irs_diagnostics(&fx.source, &diag) == YUDI_IRS_OK);
    assert(diag.retained == 1u && diag.tcs_blocked == 1u);

    /* Real execute-generated retained binding is never skipped. */
}

static void test_real_retained_not_skipped(void)
{
    IccFixture real;
    setup_fixture(&real, 5);
    assert(yudi_irs_expected_validate(&real.source, &real.expected) ==
           YUDI_IRS_OK);
    assert(yudi_irs_revalidate(&real.source, &real.expected, &real.binding,
                               &real.runtime, &real.writers, 5000) ==
           YUDI_IRS_ERR_RUNTIME);
    /* Even if live state is valid, a real retained binding is not a test
     * constructed one; the marker stays clear. */
    assert(yudi_irs_revalidate(&real.source, &real.expected, &real.binding,
                               &real.runtime, &real.writers, 5000) !=
           YUDI_IRS_OK);
}

static void test_gate_missing_unexecuted_tampered(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding tampered;
    YudiIccReleaseExpected texp;

    setup_fixture(&fx, 0);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &fx.binding);

    memset(&ticket, 0, sizeof(ticket));
    req.icc_expected = NULL;
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 1u);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    req.icc_expected = &fx.expected;

    /* Un-executed (zero) binding -> ICC seal failure. */
    {
        YudiIccReleaseBinding zero;
        memset(&zero, 0, sizeof(zero));
        req.icc_binding = &zero;
        memset(&ticket, 0, sizeof(ticket));
        assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
               YUDI_GMU31_GATE_ERR_ICC_SEAL);
        assert(res.cm3_release_attempted == 0u);
        assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
        assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
        req.icc_binding = &fx.binding;
    }

    /* Un-emitted expected (never called yudi_irs_expected). */
    {
        IccFixture unemit;
        memset(&unemit, 0, sizeof(unemit));
        begin_with_provider(&unemit.source);
        make_plan();
        assert(yudi_irs_install_plan(&unemit.source) == YUDI_IRS_OK);
        assert(yudi_irs_observe_read(&unemit.source, 100, 77, 77) ==
               YUDI_IRS_OK);
        unemit.expected = fx.expected;
        {
            YudiIccReleaseDiagnostics diag;
            assert(yudi_irs_diagnostics(&unemit.source, &diag) ==
                   YUDI_IRS_OK);
            unemit.expected.boot_session_generation =
                diag.boot_session_generation;
        }
        unemit.expected.authority_seal = 0;
        unemit.binding = fx.binding;
        req.icc_source = &unemit.source;
        req.icc_expected = &unemit.expected;
        memset(&ticket, 0, sizeof(ticket));
        assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
               YUDI_GMU31_GATE_ERR_ICC_SEAL);
        assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
        req.icc_source = &fx.source;
        req.icc_expected = &fx.expected;
    }

    /* Tampered expected/binding fields. */
    texp = fx.expected;
    texp.minimum_read_sequence = 0;
    req.icc_expected = &texp;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_SEAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    req.icc_expected = &fx.expected;

    tampered = fx.binding;
    tampered.read_sequence ^= 1u;
    req.icc_binding = &tampered;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_SEAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    req.icc_binding = &fx.binding;

    /* Cross-source binding. */
    {
        IccFixture other;
        setup_fixture(&other, 0);
        req.icc_binding = &other.binding;
        memset(&ticket, 0, sizeof(ticket));
        assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
               YUDI_GMU31_GATE_ERR_ICC_SEAL);
        req.icc_binding = &fx.binding;
    }

    /* Expired lease -> ICC_NOT_READY / WRITERS. */
    fx.runtime.expires_at = 5000;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_NOT_READY);
    assert(res.release_reason == YUDI_GMU_BLOCK_WRITERS);
    fx.runtime.expires_at = 10000;

    /* Ticket state negatives: fresh check/start and fabricated CHECKED. */
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_check(&ticket, &req, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.state == YUDI_GMU31_TICKET_EMPTY);
    assert(yudi_gmu31_start_checked(&ticket, &req, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.magic == 0u && ticket.state == YUDI_GMU31_TICKET_EMPTY);
    ticket.magic = YUDI_GMU31_TICKET_MAGIC;
    ticket.version = YUDI_GMU31_TICKET_VERSION;
    ticket.state = YUDI_GMU31_TICKET_CHECKED;
    ticket.cookie = 0xdeadbeefu;
    assert(yudi_gmu31_ticket_check(&ticket, &req, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    assert(yudi_gmu31_start_checked(&ticket, &req, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
}

static void test_gate_partial_retained(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding fields, out;

    setup_fixture(&fx, 0);
    local_setup(&lf, NULL);
    fields = fields_clean();
    fields.transport_state = YUDI_IRS_TRANSPORT_PARTIAL;
    fields.ddr_state = YUDI_IRS_DDR_UNKNOWN;
    fields.cleanup_state = YUDI_IRS_CLEANUP_RETAINED;
    fields.partial_seen = 1;
    fields.retained = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_BLOCKED);
    assert(res.release_reason == YUDI_GMU_BLOCK_TRANSPORT);
    assert(res.cm3_release_attempted == 0u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);
}

static void test_gate_unknown_retained(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding fields, out;

    setup_fixture(&fx, 0);
    local_setup(&lf, NULL);
    fields = fields_clean();
    fields.submission = YUDI_IRS_SUBMISSION_UNKNOWN;
    fields.transport_state = YUDI_IRS_TRANSPORT_UNKNOWN;
    fields.ddr_state = YUDI_IRS_DDR_UNKNOWN;
    fields.cleanup_state = YUDI_IRS_CLEANUP_UNKNOWN;
    fields.retained = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_BLOCKED);
    assert(res.release_reason == YUDI_GMU_BLOCK_TRANSPORT);
    assert(res.cm3_release_attempted == 0u);
}

static void test_gate_ddr_blocked(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding fields, out;

    setup_fixture(&fx, 0);
    local_setup(&lf, NULL);
    fields = fields_clean();
    fields.ddr_state = YUDI_IRS_DDR_FAILED;
    fields.retained = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_BLOCKED);
    assert(res.release_reason == YUDI_GMU_BLOCK_DDR);
}

static void test_gate_cleanup_blocked(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding fields, out;

    setup_fixture(&fx, 0);
    local_setup(&lf, NULL);
    fields = fields_clean();
    fields.cleanup_state = YUDI_IRS_CLEANUP_FAILED;
    fields.retained = 1;
    assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_BLOCKED);
    assert(res.release_reason == YUDI_GMU_BLOCK_CLEANUP);
}

static void test_gate_generation_changed_blocked(void)
{
    IccFixture gen;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding fields, out;

    /* Cannot forge generation_changed=1 from a clean execute. */
    {
        IccFixture fx;
        YudiIccReleaseBinding bad = fields_clean();
        setup_fixture(&fx, 0);
        bad.generation_changed = 1;
        bad.transport_state = YUDI_IRS_TRANSPORT_RETAINED;
        bad.ddr_state = YUDI_IRS_DDR_UNKNOWN;
        bad.cleanup_state = YUDI_IRS_CLEANUP_RETAINED;
        bad.retained = 1;
        assert(yudi_irs_test_binding_construct(&fx.source, &fx.expected,
                                               &bad, &out) ==
               YUDI_IRS_ERR_SEAL);
    }

    setup_fixture(&gen, 5);
    fields = fields_clean();
    fields.generation_changed = 1;
    fields.transport_state = YUDI_IRS_TRANSPORT_PARTIAL;
    fields.ddr_state = YUDI_IRS_DDR_UNKNOWN;
    fields.cleanup_state = YUDI_IRS_CLEANUP_RETAINED;
    fields.retained = 1;
    fields.partial_seen = 1;
    assert(yudi_irs_test_binding_construct(&gen.source, &gen.expected,
                                           &fields, &out) == YUDI_IRS_OK);
    assert(yudi_irs_test_release_authorize(&gen.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    req = make_request(&gen, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_BLOCKED);
    assert(res.release_reason == YUDI_GMU_BLOCK_GENERATION);
}

static void test_gate_local_stable_and_sequence(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding out;

    /* Stable field mismatch in supplied raw -> LOCAL / BLOCK_ABI. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.raw.direct[0].observed ^= 1u;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    assert(res.cm3_release_attempted == 0u);

    /* Supplied local evidence stable mismatch -> LOCAL / BLOCK_ABI. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.evidence.memory_owned = 0;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);

    /* Fresh sequence equal to the baseline floor -> MAPPING / GENERATION. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.next_seq[0] = lf.binding.local_baseline_sequence;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_MAPPING);
    assert(res.release_reason == YUDI_GMU_BLOCK_GENERATION);
    assert(res.cm3_release_attempted == 0u);

    /* Old raw sequence >= fresh sequence is rejected even if local_collect
     * accepted the fresh batch relative to the binding baseline. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.raw.direct[0].read_sequence = 100000u;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_MAPPING);
    assert(res.release_reason == YUDI_GMU_BLOCK_GENERATION);

    /* Baseline/collector backoff -> MAPPING / GENERATION. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.collector.last_local_sequence = lf.binding.local_baseline_sequence - 1u;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_MAPPING);
    assert(res.release_reason == YUDI_GMU_BLOCK_GENERATION);

    /* Local collector 64-bit sequence: high-bit baseline rejects lower
     * 64-bit sequence even when low 32 bits increase. */
    {
        LocalFixture hi;
        local_prepare(&hi, NULL);
        hi.increment = 0;
        for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
            hi.next_seq[i] = 0x100000064ull + i;
            hi.direct_mask[i] = 1u;
            hi.direct_expected[i] = 1u;
            hi.direct_observed[i] = 1u;
        }
        assert(yudi_gmu31_local_collector_init(&hi.collector) == YUDI_GES_OK);
        assert(yudi_gmu31_local_bind(&hi.collector, &hi.sources, &hi.binding,
                                     &hi.raw) == YUDI_GES_OK);
        assert(hi.binding.local_baseline_sequence == 0x100000067ull);
        for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
            hi.next_seq[i] = 0x000000065ull + i;
            hi.increment = 1;
        }
        {
            YudiGmuLocalRawEvidence raw2;
            YudiGmuLocalEvidence ev2;
            assert(yudi_gmu31_local_collect(&hi.collector, &hi.sources,
                                            &hi.binding, &raw2, &ev2) ==
                   YUDI_GES_ERR_SEQUENCE);
        }
        assert(hi.collector.poisoned == 1u);
        assert(yudi_gmu31_local_collector_init(&hi.collector) ==
               YUDI_GES_ERR_POISONED);
    }
}

static void test_gate_local_session_and_poison(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding out;

    /* Memory session token != ICC boot session -> LOCAL / BLOCK_SESSION. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, other_session);
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_SESSION);

    /* Equal boot/memory source ids -> LOCAL / BLOCK_SESSION. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &out);
    req.gmu_memory_source_id = req.icc_boot_source_id;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_SESSION);

    /* Memory callback failure -> LOCAL / BLOCK_SESSION + poison. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.fail_memory = 1;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_SESSION);
    assert(lf.collector.poisoned == 1u);
    assert(yudi_gmu31_local_collector_init(&lf.collector) ==
           YUDI_GES_ERR_POISONED);

    /* Direct callback failure -> LOCAL / HARDWARE_PRECONDITIONS. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.fail_direct_kind = YUDI_GES_DIRECT_SMMU;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS);

    /* Firmware callback failure -> LOCAL / BLOCK_FIRMWARE. */
    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    local_setup(&lf, NULL);
    lf.fail_firmware = 1;
    req = make_request(&fx, &lf, &out);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_FIRMWARE);

    /* Poisoned collector cannot be re-initialized or laundered into pass. */
    {
        YudiGmu31LocalCollector poisoned = lf.collector;
        assert(yudi_gmu31_local_collector_init(&poisoned) ==
               YUDI_GES_ERR_POISONED);
        assert(poisoned.poisoned == 1u);
    }
}

static void test_gate_clean_owner_epoch_and_ticket(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding out;

    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&fx.source, &out) == 1u);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &out);

    /* Phase C: clean receipt passes steps 2-5 and local checks; the real
     * 64-bit owner_epoch producer matches the sealed binding, so host-test
     * prepare now reaches CHECKED without touching CM3. Production build still
     * fails closed at release_ready (covered by production probes). */
    yudi_gmu31_test_decision_reset();
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_OK);
    assert(res.release_reason == YUDI_GMU_BLOCK_NONE);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 0u);
    assert(ticket.magic == YUDI_GMU31_TICKET_MAGIC);
    assert(ticket.version == YUDI_GMU31_TICKET_VERSION);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    assert(g_start_stage31_calls == 0u);

    /* A prepared ticket is not reusable by prepare. */
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    assert(res.cm3_release_attempted == 0u);
    assert(g_start_stage31_calls == 0u);

    /* Private epoch drift after sealing invalidates recompute and the gate. */
    assert(yudi_irs_test_owner_epoch_drift(&fx.source, 2u) == YUDI_IRS_OK);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_MAPPING);
    assert(res.release_reason == YUDI_GMU_BLOCK_GENERATION);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 1u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);
    assert(yudi_irs_test_owner_epoch_drift(&fx.source, 1u) == YUDI_IRS_OK);

    /* Without test authorization the gate stops at release_ready. */
    assert(yudi_irs_test_release_reset(&fx.source) == YUDI_IRS_OK);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_NOT_READY);
    assert(res.release_reason == YUDI_GMU_BLOCK_TRANSPORT);
    assert(res.cm3_release_attempted == 0u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);

    /* Failed ticket is not reusable; check/start also refuse it. */
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(yudi_gmu31_ticket_check(&ticket, &req, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(yudi_gmu31_start_checked(&ticket, &req, &res) ==
           YUDI_GMU31_GATE_ERR_TICKET);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);

    /* Input ABI checks on fresh tickets. */
    memset(&ticket, 0, sizeof(ticket));
    req.struct_version = 0;
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    req.struct_version = YUDI_GMU31_GATE_VERSION;
    memset(&ticket, 0, sizeof(ticket));
    req.poll_count = 0;
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    memset(&ticket, 0, sizeof(ticket));
    req.poll_count = 1001;
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    memset(&ticket, 0, sizeof(ticket));
    req.poll_count = 10;
    req.now = 0;
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    req.now = 5000;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(NULL, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, NULL, &res) ==
           YUDI_GMU31_GATE_ERR_INPUT);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, NULL) ==
           YUDI_GMU31_GATE_ERR_INPUT);
}

static void test_gate_decision_core_inputs(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseBinding out;

    setup_fixture(&fx, 0);
    out = construct_clean(&fx);
    assert(yudi_irs_test_release_authorize(&fx.source, &out) == YUDI_IRS_OK);
    assert(yudi_irs_release_ready(&fx.source, &out) == 1u);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &out);

    /* prepared=0 makes the decision core return DO_NOT_CALL before the
     * owner_epoch fail-closed check can run. */
    yudi_gmu31_test_decision_set(0u, 1u, 0u);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 1u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);

    /* cm3_reset != 1 yields DO_NOT_CALL. */
    local_setup(&lf, NULL);
    yudi_gmu31_test_decision_set(1u, 0u, 0u);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    assert(res.cm3_release_attempted == 0u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);

    /* device_poisoned yields DO_NOT_CALL. */
    local_setup(&lf, NULL);
    yudi_gmu31_test_decision_set(1u, 1u, 1u);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_LOCAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    assert(res.cm3_release_attempted == 0u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);

    /* All-clean injected inputs let the decision core return CALL and the real
     * owner_epoch producer satisfies the gate in host-test mode; no start call
     * is made here, so start_stage31 stays at 0. */
    local_setup(&lf, NULL);
    yudi_gmu31_test_decision_set(1u, 1u, 0u);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_OK);
    assert(res.release_reason == YUDI_GMU_BLOCK_NONE);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 0u);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    assert(g_start_stage31_calls == 0u);

    /* Reset restores defaults: CALL plus valid owner epoch, still no start. */
    local_setup(&lf, NULL);
    yudi_gmu31_test_decision_reset();
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_OK);
    assert(res.release_reason == YUDI_GMU_BLOCK_NONE);
    assert(res.cm3_release_attempted == 0u);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    assert(g_start_stage31_calls == 0u);
}

static void test_gate_tcs_zero_and_bounds(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;

    /* yudi stock FDT apps RSC DRV2 qcom,tcs-config=<2 3,...> maps ACTIVE3 to
     * TCS0..2; TCS0 is legal and must not be rejected as a zero sentinel. */
    setup_fixture_tcs(&fx, 0u, 0u);
    assert(fx.runtime.tcs == 0u && fx.binding.tcs == 0u);
    assert(fx.binding.owner_epoch == 1u);
    assert(yudi_irs_test_release_authorize(&fx.source, &fx.binding) ==
           YUDI_IRS_OK);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &fx.binding);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_OK);
    assert(res.release_reason == YUDI_GMU_BLOCK_NONE);
    assert(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    assert(res.cm3_release_attempted == 0u);
    assert(g_start_stage31_calls == 0u);

    /* Upper legal bound TCS2 also passes caller descriptor/range checks. */
    setup_fixture_tcs(&fx, 2u, 0u);
    assert(fx.runtime.tcs == 2u && fx.binding.tcs == 2u);
    assert(yudi_irs_test_release_authorize(&fx.source, &fx.binding) ==
           YUDI_IRS_OK);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &fx.binding);
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_OK);
    assert(res.release_reason == YUDI_GMU_BLOCK_NONE);
    assert(res.cm3_release_attempted == 0u);
    assert(g_start_stage31_calls == 0u);

    /* TCS3 is outside apps ACTIVE3 range [0, YUDI_IL_TCS_COUNT) and is
     * rejected at plan install before any execute/gate path. */
    {
        YudiIccReleaseSource invalid;
        memset(&invalid, 0, sizeof(invalid));
        begin_with_provider(&invalid);
        make_plan_tcs(3u);
        assert(yudi_irs_install_plan(&invalid) ==
               YUDI_IRS_ERR_TOPOLOGY);
    }
}

static void test_gate_owner_epoch_64bit_and_bypass(void)
{
    IccFixture fx;
    LocalFixture lf;
    YudiGmu31GateRequest req;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult res;
    YudiIccReleaseTransportOps ops;
    YudiIccReleaseBinding tampered;
    const uint64_t high_epoch = 0x100000001ull;

    memset(&fx, 0, sizeof(fx));
    begin_with_provider(&fx.source);
    make_plan();
    assert(yudi_irs_install_plan(&fx.source) == YUDI_IRS_OK);
    assert(yudi_irs_observe_read(&fx.source, 100, 77, 77) == YUDI_IRS_OK);
    assert(yudi_irs_expected(&fx.source, &fx.expected) == YUDI_IRS_OK);
    make_writers(&fx);
    make_runtime(&fx, 0x1234);
    fake_init(&fx.fake);
    memset(&ops, 0, sizeof(ops));
    ops.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    ops.adapter_id = "host-fake";
    ops.execute = fake_execute;
    ops.ctx = &fx.fake;
    assert(yudi_irs_attach_transport(&fx.source, &ops) == YUDI_IRS_OK);
    /* Seed a 64-bit epoch before execute: it must persist intact in binding. */
    assert(yudi_irs_test_owner_epoch_seed(&fx.source, &fx.runtime, &fx.writers,
                                          high_epoch) == YUDI_IRS_OK);
    assert(yudi_irs_execute(&fx.source, &fx.runtime, &fx.writers, 5000, 1000,
                            &fx.binding) == YUDI_IRS_OK);
    assert(fx.binding.owner_epoch == high_epoch);
    assert(yudi_irs_test_release_authorize(&fx.source, &fx.binding) ==
           YUDI_IRS_OK);
    local_setup(&lf, NULL);
    req = make_request(&fx, &lf, &fx.binding);

    /* The 32-bit gate field must fail closed rather than truncate the epoch. */
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_MAPPING);
    assert(res.release_reason == YUDI_GMU_BLOCK_WRITERS);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 1u);
    assert(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert(g_start_stage31_calls == 0u);

    /* Injected/forged epochs break the sealed binding and reject early. */
    tampered = fx.binding;
    tampered.owner_epoch = 0u;
    req.icc_binding = &tampered;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_SEAL);
    assert(res.release_reason == YUDI_GMU_BLOCK_ABI);
    tampered.owner_epoch = fx.runtime.lease_id;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_SEAL);
    tampered.owner_epoch = high_epoch + 1u;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) ==
           YUDI_GMU31_GATE_ERR_ICC_SEAL);
    req.icc_binding = &fx.binding;
    assert(g_start_stage31_calls == 0u);

    /* Ownership change after sealing invalidates gate mapping too. */
    fx.runtime.owner_id = 8u;
    memset(&ticket, 0, sizeof(ticket));
    assert(yudi_gmu31_ticket_prepare(&req, &ticket, &res) !=
           YUDI_GMU31_GATE_OK);
    assert(res.cm3_release_attempted == 0u && res.release_blocked == 1u);
    assert(g_start_stage31_calls == 0u);
}

static void test_local_digest_and_bind_sequence(void)
{
    LocalFixture lf;
    YudiGmuLocalRawEvidence raw2;
    YudiGmuLocalEvidence ev2;

    /* Binding digest consistency is recomputed, not only receipt-checked. */
    local_setup(&lf, NULL);
    assert(yudi_gmu31_local_verify(&lf.collector, &lf.sources, &lf.binding) ==
           YUDI_GES_OK);
    lf.binding.direct_digest ^= 1u;
    assert(yudi_gmu31_local_verify(&lf.collector, &lf.sources, &lf.binding) ==
           YUDI_GES_ERR_DIGEST);
    memset(&raw2, 0x5a, sizeof(raw2));
    memset(&ev2, 0x5a, sizeof(ev2));
    assert(yudi_gmu31_local_collect(&lf.collector, &lf.sources, &lf.binding,
                                    &raw2, &ev2) == YUDI_GES_ERR_DIGEST);
    assert(raw2.direct_valid_mask == 0u && ev2.memory_owned == 0u);

    /* Bind requires strictly increasing batch sequences; duplicates poison. */
    local_prepare(&lf, NULL);
    lf.increment = 0;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
        lf.next_seq[i] = 200u;
    assert(yudi_gmu31_local_collector_init(&lf.collector) == YUDI_GES_OK);
    assert(yudi_gmu31_local_bind(&lf.collector, &lf.sources, &lf.binding,
                                 &lf.raw) == YUDI_GES_ERR_SEQUENCE);
    assert(lf.collector.poisoned == 1u);
    assert(yudi_gmu31_local_collector_init(&lf.collector) ==
           YUDI_GES_ERR_POISONED);

    /* Decreasing sequences at bind are rejected the same way. */
    local_prepare(&lf, NULL);
    lf.increment = 0;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
        lf.next_seq[i] = 204u - i;
    assert(yudi_gmu31_local_collector_init(&lf.collector) == YUDI_GES_OK);
    assert(yudi_gmu31_local_bind(&lf.collector, &lf.sources, &lf.binding,
                                 &lf.raw) == YUDI_GES_ERR_SEQUENCE);
    assert(lf.collector.poisoned == 1u);

    /* A second bind must stay above the collector's existing baseline. */
    local_prepare(&lf, NULL);
    assert(yudi_gmu31_local_collector_init(&lf.collector) == YUDI_GES_OK);
    assert(yudi_gmu31_local_bind(&lf.collector, &lf.sources, &lf.binding,
                                 &lf.raw) == YUDI_GES_OK);
    assert(lf.binding.local_baseline_sequence == 103u);
    lf.next_seq[0] = 103u;
    lf.next_seq[1] = 104u;
    lf.next_seq[2] = 105u;
    lf.next_seq[3] = 106u;
    assert(yudi_gmu31_local_bind(&lf.collector, &lf.sources, &lf.binding,
                                 &lf.raw) == YUDI_GES_ERR_SEQUENCE);
    assert(lf.collector.poisoned == 1u);
    assert(lf.collector.last_local_sequence == 103u);
}

typedef void (*TestFn)(void);

static int run_test(const char *name, TestFn fn)
{
    pid_t pid = fork();
    int status = 0;
    if (pid == 0) {
        g_provider_rc = 0;
        g_provider_calls = 0;
        g_start_stage31_calls = 0;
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
    failed += run_test("icc-revalidate-basic", test_revalidate_basic);
    failed += run_test("construct-and-reset",
                       test_construct_and_reset_rules);
    failed += run_test("constructed-retained-skip",
                       test_constructed_retained_revalidate_skip);
    failed += run_test("gate-missing-unexecuted-tampered",
                       test_gate_missing_unexecuted_tampered);
    failed += run_test("real-retained-not-skipped",
                       test_real_retained_not_skipped);
    failed += run_test("gate-partial-retained",
                       test_gate_partial_retained);
    failed += run_test("gate-unknown-retained",
                       test_gate_unknown_retained);
    failed += run_test("gate-ddr-blocked", test_gate_ddr_blocked);
    failed += run_test("gate-cleanup-blocked", test_gate_cleanup_blocked);
    failed += run_test("gate-generation-blocked",
                       test_gate_generation_changed_blocked);
    failed += run_test("gate-local-stable-sequence",
                       test_gate_local_stable_and_sequence);
    failed += run_test("gate-local-session-poison",
                       test_gate_local_session_and_poison);
    failed += run_test("gate-clean-owner-epoch-ticket",
                       test_gate_clean_owner_epoch_and_ticket);
    failed += run_test("gate-decision-core-inputs",
                       test_gate_decision_core_inputs);
    failed += run_test("gate-owner-epoch-64bit-bypass",
                       test_gate_owner_epoch_64bit_and_bypass);
    failed += run_test("gate-tcs-zero-and-bounds",
                       test_gate_tcs_zero_and_bounds);
    failed += run_test("local-digest-bind-sequence",
                       test_local_digest_and_bind_sequence);
    if (failed) {
        fprintf(stderr, "gmu31 gate host tests: %d FAILED\n", failed);
        return 1;
    }
    puts("PASS: host-only ICC revalidate, readiness seam and stage31 gate checks");
    return 0;
}
