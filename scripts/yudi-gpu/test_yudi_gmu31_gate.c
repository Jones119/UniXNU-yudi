/* Host tests for the stage31 gate and GMU local-only collector.
 * No hardware, no MMIO, no RPMh send, no CM3 write: every ICC/low-level
 * symbol is a host stub with the frozen v7 signature. */
#include "yudi_gmu31_gate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint8_t g_session[YUDI_IRS_SESSION_BYTES] = {
    0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
    0x48, 0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f
};
static int g_boot_id = 1;
static int g_memory_id = 2;

static int g_fail_expected = YUDI_IRS_OK;
static int g_fail_binding = YUDI_IRS_OK;
static int g_revalidate_rc = YUDI_IRS_OK;
static unsigned g_release_ready = 1u;
static uint32_t g_evidence_block = YUDI_GMU_BLOCK_NONE;
static YudiGmuStatus g_low_status = YUDI_GMU_OK;
static unsigned g_low_attempted = 1u;
static unsigned g_low_calls = 0;
static unsigned g_expected_calls = 0;
static unsigned g_binding_calls = 0;
static unsigned g_revalidate_calls = 0;
static unsigned g_ready_calls = 0;
static unsigned g_evidence_calls = 0;
static YudiGmuReleaseExpected g_last_want;
static YudiGmuReleaseEvidence g_last_ev;
static unsigned g_last_poll_count = 0;

int yudi_irs_expected_validate(const YudiIccReleaseSource *source,
                               const YudiIccReleaseExpected *expected)
{
    CHECK(source != NULL && expected != NULL);
    ++g_expected_calls;
    return g_fail_expected;
}

int yudi_irs_binding_validate(const YudiIccReleaseSource *source,
                              const YudiIccReleaseBinding *binding)
{
    CHECK(source != NULL && binding != NULL);
    ++g_binding_calls;
    return g_fail_binding;
}

int yudi_irs_revalidate(const YudiIccReleaseSource *source,
                        const YudiIccReleaseExpected *expected,
                        const YudiIccReleaseBinding *binding,
                        YudiIccRuntime *runtime,
                        const YudiRscRegistrySnapshot *writers,
                        uint64_t now)
{
    CHECK(source != NULL && expected != NULL && binding != NULL);
    CHECK(runtime != NULL && writers != NULL && now != 0u);
    ++g_revalidate_calls;
    return g_revalidate_rc;
}

unsigned yudi_irs_release_ready(const YudiIccReleaseSource *source,
                                const YudiIccReleaseBinding *binding)
{
    CHECK(source != NULL && binding != NULL);
    ++g_ready_calls;
    return g_release_ready;
}

uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *want,
                                         const YudiGmuReleaseEvidence *ev,
                                         YudiGmuStatus *out_status)
{
    CHECK(want != NULL && ev != NULL);
    ++g_evidence_calls;
    g_last_want = *want;
    g_last_ev = *ev;
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return g_evidence_block;
}

YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *device,
                                     const YudiGmuOps *ops,
                                     const YudiGmuReleaseExpected *want,
                                     const YudiGmuReleaseEvidence *ev,
                                     unsigned poll_count, YudiGmuResult *out)
{
    CHECK(device != NULL && ops != NULL && want != NULL && ev != NULL);
    CHECK(out != NULL);
    ++g_low_calls;
    g_last_poll_count = poll_count;
    out->stage = YUDI_GMU_STAGE_PREREQUISITE;
    out->cm3_release_attempted = g_low_attempted;
    out->release_blocked = g_low_status == YUDI_GMU_OK ? 0u : 1u;
    out->release_reason = g_low_status == YUDI_GMU_OK ? 0u
                                                     : YUDI_GMU_BLOCK_TRANSPORT;
    return g_low_status;
}

/* ------------------------------------------------------------------------- */
/* Local source fake                                                         */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t token[YUDI_GES_SESSION_BYTES];
    uint32_t owned;
    int fail_direct;
    int freeze_sequence;
    uint64_t next_sequence;
    unsigned direct_calls;
    unsigned firmware_calls;
    unsigned memory_calls;
    YudiGesDirectRead direct[YUDI_GES_DIRECT_COUNT];
    YudiGesFirmware firmware;
    YudiGesMemory memory;
} FakeLocal;

static void fake_local_good(FakeLocal *f)
{
    memset(f, 0, sizeof(*f));
    memcpy(f->token, g_session, sizeof(f->token));
    f->owned = 1u;
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        f->direct[i].mask = 0x3u;
        f->direct[i].expected = 0x1u;
        f->direct[i].observed = 0x1u;
    }
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].mask = 0x8u;
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].expected = 0u;
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].observed = 0u;
    f->firmware.payload_blocks = YUDI_GES_FW_PAYLOAD_BLOCKS;
    f->firmware.payload_bytes = YUDI_GES_FW_PAYLOAD_BYTES;
    f->firmware.prealloc_blocks = YUDI_GES_FW_PREALLOC_BLOCKS;
    f->firmware.barrier_done = 1u;
    memcpy(f->memory.boot_session, f->token, sizeof(f->memory.boot_session));
    f->memory.owned = 1u;
    f->next_sequence = 1000u;
}

static int cb_direct(void *cookie, unsigned kind, YudiGesDirectRead *out)
{
    FakeLocal *f = cookie;
    ++f->direct_calls;
    if (f->fail_direct) return -1;
    if (kind >= YUDI_GES_DIRECT_COUNT) return -1;
    *out = f->direct[kind];
    if (!f->freeze_sequence) {
        f->next_sequence += 1u;
        out->read_sequence = f->next_sequence;
    } else {
        out->read_sequence = 50u;
    }
    return 0;
}

static int cb_firmware(void *cookie, YudiGesFirmware *out)
{
    FakeLocal *f = cookie;
    ++f->firmware_calls;
    *out = f->firmware;
    return 0;
}

static int cb_memory(void *cookie, YudiGesMemory *out)
{
    FakeLocal *f = cookie;
    ++f->memory_calls;
    *out = f->memory;
    return 0;
}

static YudiGmu31LocalSources local_sources_of(FakeLocal *f)
{
    YudiGmu31LocalSources sources;
    memset(&sources, 0, sizeof(sources));
    sources.cookie = f;
    sources.direct_read = cb_direct;
    sources.firmware_report = cb_firmware;
    sources.memory_session = cb_memory;
    return sources;
}

/* ------------------------------------------------------------------------- */
/* Gate fixture                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    YudiIccReleaseSource source;
    YudiIccReleaseExpected expected;
    YudiIccReleaseBinding binding;
    YudiIccRuntime runtime;
    YudiRscRegistrySnapshot writers;
    YudiGmuDevice device;
    YudiGmuOps ops;
    YudiGmu31LocalCollector collector;
    YudiGmu31LocalSources sources;
    YudiGmu31LocalBinding local_binding;
    YudiGmuLocalRawEvidence old_raw;
    YudiGmuLocalEvidence old_evidence;
    FakeLocal fake;
    YudiGmu31GateRequest request;
} Fixture;

static void fill_hash(uint8_t *hash, unsigned seed)
{
    for (unsigned i = 0; i < YUDI_IRS_HASH_BYTES; ++i)
        hash[i] = (uint8_t)(seed + i * 3u + 1u);
}

static void reset_gate_stubs(void)
{
    g_fail_expected = YUDI_IRS_OK;
    g_fail_binding = YUDI_IRS_OK;
    g_revalidate_rc = YUDI_IRS_OK;
    g_release_ready = 1u;
    g_evidence_block = YUDI_GMU_BLOCK_NONE;
    g_low_status = YUDI_GMU_OK;
    g_low_attempted = 1u;
    g_low_calls = 0;
    g_expected_calls = 0;
    g_binding_calls = 0;
    g_revalidate_calls = 0;
    g_ready_calls = 0;
    g_evidence_calls = 0;
    g_last_poll_count = 0;
    memset(&g_last_want, 0, sizeof(g_last_want));
    memset(&g_last_ev, 0, sizeof(g_last_ev));
}

static void fixture_init(Fixture *fx)
{
    memset(fx, 0, sizeof(*fx));
    reset_gate_stubs();
    fx->source.magic = YUDI_IRS_MAGIC;
    fx->source.initialized = 1u;
    fx->source.slot = 0u;
    fx->source.cookie = 0x55u;

    fx->expected.struct_version = YUDI_IRS_VERSION;
    fx->expected.struct_size = sizeof(fx->expected);
    memcpy(fx->expected.boot_session, g_session, YUDI_IRS_SESSION_BYTES);
    fx->expected.boot_session_generation = 7u;
    fx->expected.minimum_read_sequence = 500u;
    fx->expected.software_ledger_generation = 11u;
    fx->expected.topology_revision = 0x2026u;
    fx->expected.cmd_db_revision = 3u;
    fill_hash(fx->expected.plan_hash, 0x11);
    fill_hash(fx->expected.topology_hash, 0x22);
    fill_hash(fx->expected.cmd_db_hash, 0x33);
    fx->expected.authority_seal = 0xbeefu;

    fx->binding.struct_version = YUDI_IRS_VERSION;
    fx->binding.struct_size = sizeof(fx->binding);
    memcpy(fx->binding.boot_session, g_session, YUDI_IRS_SESSION_BYTES);
    fx->binding.boot_session_generation = 7u;
    fx->binding.read_sequence = 900u;
    fx->binding.software_ledger_generation = 11u;
    fx->binding.observed_software_generation = 11u;
    fx->binding.generation_before = 11u;
    fx->binding.generation_after = 11u;
    fx->binding.topology_revision = 0x2026u;
    fx->binding.cmd_db_revision = 3u;
    memcpy(fx->binding.plan_hash, fx->expected.plan_hash, YUDI_IRS_HASH_BYTES);
    memcpy(fx->binding.topology_hash, fx->expected.topology_hash,
           YUDI_IRS_HASH_BYTES);
    memcpy(fx->binding.cmd_db_hash, fx->expected.cmd_db_hash,
           YUDI_IRS_HASH_BYTES);
    fx->binding.lease_id = 0x77u;
    fx->binding.owner_id = 3u;
    fx->binding.tcs = 1u;
    fx->binding.domain = YUDI_IRS_DOMAIN_APPS;
    fx->binding.drv = YUDI_RSC_DRV_APPS;
    fx->binding.lease_state = YUDI_IL_LEASE_HELD;
    fx->binding.transport_state = YUDI_IRS_TRANSPORT_COMPLETE;
    fx->binding.ddr_state = YUDI_IRS_DDR_COMPLETE;
    fx->binding.cleanup_state = YUDI_IRS_CLEANUP_COMPLETE;
    fx->binding.source_kind = YUDI_IRS_SOURCE_PLATFORM_SNAPSHOT;
    fx->binding.backend = YUDI_IRS_BACKEND_FAKE_HOST;
    fx->binding.host_only = 1u;
    fx->binding.submission = YUDI_IRS_SUBMISSION_SUBMITTED;
    fx->binding.writer_registry_verified = 1u;
    fx->binding.same_drv_unregistered_writers = 0u;
    fx->binding.registered_writers_lock_bound = 1u;
    fx->binding.other_writers_state = YUDI_IRS_OTHER_WRITERS_NONE;
    fx->binding.authenticated = 1u;
    fx->binding.binding_seal = 0xcafeu;

    fx->runtime.initialized = 1u;
    fx->writers.init_state = YUDI_RSC_RUNTIME_READY;

    fx->device.magic = 0x474d55u;
    fake_local_good(&fx->fake);
    fx->sources = local_sources_of(&fx->fake);

    CHECK(yudi_gmu31_local_collector_init(&fx->collector) == YUDI_GES_OK);
    CHECK(yudi_gmu31_local_bind(&fx->collector, &fx->sources,
                                &fx->local_binding, &fx->old_raw) ==
          YUDI_GES_OK);
    CHECK(yudi_gmu31_local_collect(&fx->collector, &fx->sources,
                                   &fx->local_binding, &fx->old_raw,
                                   &fx->old_evidence) == YUDI_GES_OK);

    memset(&fx->request, 0, sizeof(fx->request));
    fx->request.struct_version = YUDI_GMU31_GATE_REQUEST_VERSION;
    fx->request.struct_size = sizeof(fx->request);
    fx->request.icc_source = &fx->source;
    fx->request.icc_expected = &fx->expected;
    fx->request.icc_binding = &fx->binding;
    fx->request.icc_runtime = &fx->runtime;
    fx->request.icc_writers = &fx->writers;
    fx->request.now = 1000u;
    fx->request.gmu_local_collector = &fx->collector;
    fx->request.gmu_local_sources = &fx->sources;
    fx->request.gmu_local_binding = &fx->local_binding;
    fx->request.gmu_local_raw = &fx->old_raw;
    fx->request.gmu_local_evidence = &fx->old_evidence;
    fx->request.icc_boot_source_id = &g_boot_id;
    fx->request.gmu_memory_source_id = &g_memory_id;
    fx->request.device = &fx->device;
    fx->request.ops = &fx->ops;
    fx->request.poll_count = 4u;
}

static void assert_blocked(const YudiGmuResult *r, uint32_t reason)
{
    CHECK(r->stage == YUDI_GMU_STAGE_PREREQUISITE);
    CHECK(r->cm3_release_attempted == 0u);
    CHECK(r->release_blocked == 1u);
    CHECK(r->release_reason == reason);
}

/* ------------------------------------------------------------------------- */
/* Tests                                                                     */
/* ------------------------------------------------------------------------- */

static void test_local_collector(void)
{
    FakeLocal fake;
    FakeLocal old_fake;
    YudiGmu31LocalSources sources;
    YudiGmu31LocalCollector collector;
    YudiGmu31LocalBinding binding;
    YudiGmuLocalRawEvidence raw;
    YudiGmuLocalEvidence ev;

    fake_local_good(&fake);
    sources = local_sources_of(&fake);
    CHECK(yudi_gmu31_local_collector_init(NULL) == YUDI_GES_ERR_INPUT);
    memset(&collector, 0, sizeof(collector));
    CHECK(yudi_gmu31_local_collector_init(&collector) == YUDI_GES_OK);
    CHECK(collector.magic == YUDI_GES_MAGIC);

    CHECK(yudi_gmu31_local_bind(&collector, &sources, &binding, &raw) ==
          YUDI_GES_OK);
    CHECK(binding.magic == YUDI_GMU31_LOCAL_BINDING_MAGIC);
    CHECK(binding.version == YUDI_GMU31_LOCAL_BINDING_VERSION);
    CHECK(binding.state == YUDI_GMU31_LOCAL_BINDING_BOUND);
    CHECK(binding.source_mask == YUDI_GMU31_LOCAL_SRC_ALL);
    CHECK(binding.local_baseline_sequence == 1004u);
    CHECK(collector.last_local_sequence == 1004u);
    CHECK(binding.direct_digest && binding.firmware_digest &&
          binding.memory_digest && binding.stable_digest &&
          binding.local_receipt);

    unsigned direct_before = fake.direct_calls;
    CHECK(yudi_gmu31_local_verify(&collector, &sources, &binding) ==
          YUDI_GES_OK);
    CHECK(fake.direct_calls == direct_before);
    CHECK(collector.last_local_sequence == 1004u);
    CHECK(collector.collects == 0u);

    CHECK(yudi_gmu31_local_collect(&collector, &sources, &binding, &raw,
                                   &ev) == YUDI_GES_OK);
    CHECK(collector.last_local_sequence == 1008u);
    CHECK(collector.collects == 1u);
    CHECK(ev.struct_version == YUDI_GMU_LOCAL_EVIDENCE_VERSION);
    CHECK(ev.struct_size == sizeof(ev));
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.memory_owned == 1u);
    CHECK(memcmp(ev.memory_boot_session, g_session,
                 YUDI_GES_SESSION_BYTES) == 0);

    /* Sequence replay (same batch) is rejected. */
    old_fake = fake;
    fake.freeze_sequence = 1;
    unsigned calls_before = collector.collects;
    CHECK(yudi_gmu31_local_collect(&collector, &sources, &binding, &raw,
                                   &ev) == YUDI_GES_ERR_SEQUENCE);
    CHECK(collector.poisoned == 1u);
    CHECK(collector.collects == calls_before);
    CHECK(yudi_gmu31_local_collector_init(&collector) ==
          YUDI_GES_ERR_POISONED);
    fake = old_fake;
    CHECK(yudi_gmu31_local_collect(&collector, &sources, &binding, &raw,
                                   &ev) == YUDI_GES_ERR_POISONED);

    /* Stable field mismatch between binding and fresh read is DIGEST. */
    fake_local_good(&fake);
    sources = local_sources_of(&fake);
    memset(&collector, 0, sizeof(collector));
    CHECK(yudi_gmu31_local_collector_init(&collector) == YUDI_GES_OK);
    CHECK(yudi_gmu31_local_bind(&collector, &sources, &binding, &raw) ==
          YUDI_GES_OK);
    fake.direct[0].observed = 0x2u;
    CHECK(yudi_gmu31_local_collect(&collector, &sources, &binding, &raw,
                                   &ev) == YUDI_GES_ERR_DIGEST);
    CHECK(collector.poisoned == 1u);

    /* Binding receipt tamper is rejected by verify/collect. */
    fake_local_good(&fake);
    sources = local_sources_of(&fake);
    memset(&collector, 0, sizeof(collector));
    CHECK(yudi_gmu31_local_collector_init(&collector) == YUDI_GES_OK);
    CHECK(yudi_gmu31_local_bind(&collector, &sources, &binding, &raw) ==
          YUDI_GES_OK);
    YudiGmu31LocalBinding tampered = binding;
    tampered.local_receipt ^= 1u;
    CHECK(yudi_gmu31_local_verify(&collector, &sources, &tampered) ==
          YUDI_GES_ERR_DIGEST);
    CHECK(yudi_gmu31_local_collect(&collector, &sources, &tampered, &raw,
                                   &ev) == YUDI_GES_ERR_DIGEST);

    /* Zero-mask / missing callback / zero memory ownership are refused. */
    fake_local_good(&fake);
    sources = local_sources_of(&fake);
    fake.direct[1].mask = 0u;
    memset(&collector, 0, sizeof(collector));
    CHECK(yudi_gmu31_local_collector_init(&collector) == YUDI_GES_OK);
    CHECK(yudi_gmu31_local_bind(&collector, &sources, &binding, &raw) ==
          YUDI_GES_ERR_WILDCARD);
    CHECK(collector.poisoned == 1u);

    fake_local_good(&fake);
    sources = local_sources_of(&fake);
    sources.memory_session = NULL;
    memset(&collector, 0, sizeof(collector));
    CHECK(yudi_gmu31_local_collector_init(&collector) == YUDI_GES_OK);
    CHECK(yudi_gmu31_local_bind(&collector, &sources, &binding, &raw) ==
          YUDI_GES_ERR_INPUT);
}

static void test_ticket_state_machine(void)
{
    Fixture fx;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult result;

    fixture_init(&fx);
    memset(&ticket, 0, sizeof(ticket));
    memset(&result, 0xa5, sizeof(result));

    /* NULL request/out_result/ticket are INPUT. */
    CHECK(yudi_gmu31_ticket_prepare(NULL, &ticket, NULL) ==
          YUDI_GMU31_GATE_ERR_INPUT);
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, NULL) ==
          YUDI_GMU31_GATE_ERR_INPUT);
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, NULL, &result) ==
          YUDI_GMU31_GATE_ERR_INPUT);
    assert_blocked(&result, YUDI_GMU_BLOCK_ABI);

    /* Full success path: prepare -> check -> start_checked once. */
    fixture_init(&fx);
    memset(&ticket, 0, sizeof(ticket));
    memset(&result, 0xa5, sizeof(result));
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_OK);
    CHECK(ticket.magic == YUDI_GMU31_TICKET_MAGIC);
    CHECK(ticket.version == YUDI_GMU31_TICKET_VERSION);
    CHECK(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    CHECK(ticket.cookie != 0u);
    CHECK(result.cm3_release_attempted == 0u);
    CHECK(g_low_calls == 0u);
    CHECK(g_expected_calls == 1u && g_binding_calls == 1u &&
          g_revalidate_calls == 1u && g_ready_calls == 1u);

    /* prepare cannot reuse a checked ticket. */
    YudiGmu31ReleaseTicket saved = ticket;
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(memcmp(&ticket, &saved, sizeof(ticket)) == 0);
    assert_blocked(&result, YUDI_GMU_BLOCK_ABI);

    CHECK(yudi_gmu31_ticket_check(&ticket, &fx.request, &result) ==
          YUDI_GMU31_GATE_OK);
    CHECK(ticket.state == YUDI_GMU31_TICKET_CHECKED);
    CHECK(result.cm3_release_attempted == 0u);
    CHECK(g_low_calls == 0u);

    CHECK(g_last_want.session_id != 0u);
    CHECK(g_last_want.topology_revision == 0x2026u);
    CHECK(g_last_ev.struct_version == YUDI_GMU_RELEASE_EVIDENCE_VERSION);
    CHECK(g_last_ev.transport_state == YUDI_GMU_TRANSPORT_COMPLETE);
    CHECK(g_last_ev.ddr_state == YUDI_GMU_DDR_STATE_COMPLETE);
    CHECK(g_last_ev.cleanup_state == YUDI_GMU_CLEANUP_COMPLETE);
    CHECK(g_last_ev.writer_registry_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(g_last_ev.memory_session_state == YUDI_GMU_EVIDENCE_VERIFIED);

    CHECK(yudi_gmu31_start_checked(&ticket, &fx.request, &result) ==
          YUDI_GMU31_GATE_OK);
    CHECK(ticket.state == YUDI_GMU31_TICKET_CONSUMED);
    CHECK(g_low_calls == 1u && g_last_poll_count == 4u);
    CHECK(result.cm3_release_attempted == 1u);

    /* Consumed ticket cannot run/check/prepare again. */
    CHECK(yudi_gmu31_start_checked(&ticket, &fx.request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(ticket.state == YUDI_GMU31_TICKET_CONSUMED);
    assert_blocked(&result, YUDI_GMU_BLOCK_ABI);
    CHECK(g_low_calls == 1u);
    CHECK(yudi_gmu31_ticket_check(&ticket, &fx.request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);

    /* Forged ticket cookie is rejected. */
    fixture_init(&fx);
    memset(&ticket, 0, sizeof(ticket));
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_OK);
    YudiGmu31ReleaseTicket forged = ticket;
    forged.cookie ^= 0x1234u;
    CHECK(yudi_gmu31_ticket_check(&forged, &fx.request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    forged = ticket;
    forged.magic ^= 1u;
    CHECK(yudi_gmu31_start_checked(&forged, &fx.request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(g_low_calls == 0u);

    /* Cross-source ticket is rejected. */
    YudiIccReleaseSource other_source = fx.source;
    other_source.cookie = 0x99u;
    YudiGmu31GateRequest other_request = fx.request;
    other_request.icc_source = &other_source;
    CHECK(yudi_gmu31_start_checked(&ticket, &other_request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(g_low_calls == 0u);

    /* prepare failure makes the ticket unusable. */
    fixture_init(&fx);
    reset_gate_stubs();
    g_release_ready = 0u;
    memset(&ticket, 0, sizeof(ticket));
    memset(&result, 0xa5, sizeof(result));
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_ERR_ICC_NOT_READY);
    CHECK(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    CHECK(ticket.magic == YUDI_GMU31_TICKET_MAGIC);
    assert_blocked(&result, YUDI_GMU_BLOCK_TRANSPORT);
    CHECK(g_low_calls == 0u);
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);

    /* start_checked pre-write low-level failure vs post-write failure. */
    fixture_init(&fx);
    reset_gate_stubs();
    g_low_status = YUDI_GMU_IO;
    g_low_attempted = 0u;
    memset(&ticket, 0, sizeof(ticket));
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_OK);
    CHECK(yudi_gmu31_start_checked(&ticket, &fx.request, &result) ==
          (int)YUDI_GMU_IO);
    CHECK(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    CHECK(result.cm3_release_attempted == 0u);
    CHECK(g_low_calls == 1u);
    CHECK(yudi_gmu31_start_checked(&ticket, &fx.request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(g_low_calls == 1u);

    fixture_init(&fx);
    reset_gate_stubs();
    g_low_status = YUDI_GMU_TIMEOUT;
    g_low_attempted = 1u;
    memset(&ticket, 0, sizeof(ticket));
    CHECK(yudi_gmu31_ticket_prepare(&fx.request, &ticket, &result) ==
          YUDI_GMU31_GATE_OK);
    CHECK(yudi_gmu31_start_checked(&ticket, &fx.request, &result) ==
          (int)YUDI_GMU_TIMEOUT);
    CHECK(ticket.state == YUDI_GMU31_TICKET_FAILED_POST_WRITE);
    CHECK(result.cm3_release_attempted == 1u);
    CHECK(g_low_calls == 1u);
    CHECK(yudi_gmu31_start_checked(&ticket, &fx.request, &result) ==
          YUDI_GMU31_GATE_ERR_TICKET);
    CHECK(g_low_calls == 1u);
}

static void expect_prepare_error(Fixture *fx, int expected_rc,
                                 uint32_t expected_reason)
{
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult result;
    memset(&ticket, 0, sizeof(ticket));
    memset(&result, 0xa5, sizeof(result));
    CHECK(yudi_gmu31_ticket_prepare(&fx->request, &ticket, &result) ==
          expected_rc);
    if (expected_rc == YUDI_GMU31_GATE_ERR_INPUT)
        CHECK(ticket.state == YUDI_GMU31_TICKET_EMPTY &&
              ticket.magic == 0u);
    else
        CHECK(ticket.state == YUDI_GMU31_TICKET_FAILED_PRE_WRITE);
    assert_blocked(&result, expected_reason);
    CHECK(g_low_calls == 0u);
}

static void test_icc_gate_negatives(void)
{
    Fixture fx;

    fixture_init(&fx);
    fx.request.now = 0u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_INPUT,
                         YUDI_GMU_BLOCK_ABI);

    fixture_init(&fx);
    fx.request.poll_count = 0u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_INPUT,
                         YUDI_GMU_BLOCK_ABI);
    fx.request.poll_count = 1001u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_INPUT,
                         YUDI_GMU_BLOCK_ABI);

    fixture_init(&fx);
    fx.request.struct_version = 2u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_INPUT,
                         YUDI_GMU_BLOCK_ABI);
    fixture_init(&fx);
    fx.request.icc_binding = NULL;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_INPUT,
                         YUDI_GMU_BLOCK_ABI);

    fixture_init(&fx);
    g_fail_expected = YUDI_IRS_ERR_SEAL;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_SEAL,
                         YUDI_GMU_BLOCK_ABI);
    CHECK(g_binding_calls == 0u && g_revalidate_calls == 0u);

    fixture_init(&fx);
    g_fail_binding = YUDI_IRS_ERR_SESSION;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_SEAL,
                         YUDI_GMU_BLOCK_SESSION);
    CHECK(g_revalidate_calls == 0u);

    fixture_init(&fx);
    g_revalidate_rc = YUDI_IRS_ERR_SESSION;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_SEAL,
                         YUDI_GMU_BLOCK_SESSION);

    fixture_init(&fx);
    g_revalidate_rc = YUDI_IRS_ERR_GENERATION;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_MAPPING,
                         YUDI_GMU_BLOCK_GENERATION);

    fixture_init(&fx);
    g_revalidate_rc = YUDI_IRS_ERR_RUNTIME;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_NOT_READY,
                         YUDI_GMU_BLOCK_WRITERS);

    fixture_init(&fx);
    g_revalidate_rc = YUDI_IL_ERR_UNSUPPORTED_TRANSPORT;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_NOT_READY,
                         YUDI_GMU_BLOCK_TRANSPORT);

    fixture_init(&fx);
    g_revalidate_rc = YUDI_IRS_ERR_RETAINED;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_TRANSPORT);

    fixture_init(&fx);
    g_release_ready = 0u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_NOT_READY,
                         YUDI_GMU_BLOCK_TRANSPORT);
    CHECK(g_ready_calls == 1u && g_evidence_calls == 0u);

    fixture_init(&fx);
    fx.binding.submission = YUDI_IRS_SUBMISSION_UNKNOWN;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_TRANSPORT);

    fixture_init(&fx);
    fx.binding.retained = 1u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_TRANSPORT);

    fixture_init(&fx);
    fx.binding.partial_seen = 1u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_TRANSPORT);

    fixture_init(&fx);
    fx.binding.generation_changed = 1u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_GENERATION);

    fixture_init(&fx);
    fx.binding.ddr_state = YUDI_IRS_DDR_REJECTED;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_DDR);

    fixture_init(&fx);
    fx.binding.cleanup_state = YUDI_IRS_CLEANUP_FAILED;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_CLEANUP);

    fixture_init(&fx);
    fx.binding.writer_registry_verified = 0u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_WRITERS);

    fixture_init(&fx);
    fx.binding.backend = YUDI_IRS_BACKEND_NONE;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_TRANSPORT);

    fixture_init(&fx);
    fx.binding.lease_state = YUDI_IL_LEASE_RELEASED;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_ICC_NOT_READY,
                         YUDI_GMU_BLOCK_WRITERS);

    fixture_init(&fx);
    fx.binding.read_sequence = fx.expected.minimum_read_sequence - 1u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_MAPPING,
                         YUDI_GMU_BLOCK_GENERATION);

    fixture_init(&fx);
    fx.binding.boot_session[0] ^= 0xffu;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_MAPPING,
                         YUDI_GMU_BLOCK_SESSION);

    fixture_init(&fx);
    fx.binding.topology_revision += 1u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_MAPPING,
                         YUDI_GMU_BLOCK_GENERATION);

    fixture_init(&fx);
    fx.expected.topology_hash[0] ^= 0x01u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_MAPPING,
                         YUDI_GMU_BLOCK_GENERATION);
}

static void test_local_gate_negatives(void)
{
    Fixture fx;

    /* Collector poison from a failed local read is rejected as LOCAL/ABI. */
    fixture_init(&fx);
    fx.fake.fail_direct = 1;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS);
    CHECK(fx.collector.poisoned == 1u);

    /* Old raw stable field differs from the freshly collected stable fields. */
    fixture_init(&fx);
    fx.old_raw.direct[0].observed ^= 1u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_ABI);

    /* Old local evidence state is not VERIFIED. */
    fixture_init(&fx);
    fx.old_evidence.smmu_state = YUDI_GMU_EVIDENCE_CURRENT;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS);

    /* Firmware shape mismatch. */
    fixture_init(&fx);
    fx.old_raw.firmware.payload_bytes -= 4u;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_FIRMWARE);

    /* Boot/memory source identity must be independent. */
    fixture_init(&fx);
    fx.request.gmu_memory_source_id = fx.request.icc_boot_source_id;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_SESSION);

    /* memory_session token must equal icc_expected.boot_session. */
    fixture_init(&fx);
    fx.expected.boot_session[3] ^= 0x5au;
    memcpy(fx.binding.boot_session, fx.expected.boot_session,
           YUDI_IRS_SESSION_BYTES);
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_SESSION);

    /* Frozen local sequence fails strictly increasing check. */
    fixture_init(&fx);
    fx.fake.freeze_sequence = 1;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_MAPPING,
                         YUDI_GMU_BLOCK_GENERATION);

    /* Low-level evidence-check wired failure. */
    fixture_init(&fx);
    g_evidence_block = YUDI_GMU_BLOCK_DDR;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_BLOCKED,
                         YUDI_GMU_BLOCK_DDR);

    fixture_init(&fx);
    g_evidence_block = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
    expect_prepare_error(&fx, YUDI_GMU31_GATE_ERR_LOCAL,
                         YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS);
}

int main(void)
{
    test_local_collector();
    test_ticket_state_machine();
    test_icc_gate_negatives();
    test_local_gate_negatives();
    puts("PASS: yudi GMU31 gate host tests");
    return 0;
}
