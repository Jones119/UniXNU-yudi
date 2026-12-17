/* Host tests for the pure C gmu31 XNU adapter/decision core and stage31 write
 * gate.  No hardware, no IOKit and no real yudi_gmu_start_stage31. */
#include "yudi_gmu31_xnu.h"
#include "yudi_gmu_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const char kLedger[] = "ledger-g11:gpu,display,keyboard,ufs";
static const char kTopology[] = "topology-v1:gpucc=0x3d90000,nodes=12,paths=31";

typedef struct {
    uint8_t boot_uuid[YUDI_GES_SESSION_BYTES];
    uint8_t memory_uuid[YUDI_GES_SESSION_BYTES];
    uint64_t boot_generation;
    uint64_t sequence;
    unsigned boot_reads;
    unsigned fail_boot_at_read;
    unsigned swap_boot_at_read;
    int fail_boot;
    int sequence_mode; /* 0=increment, 1=freeze, 2=zero, 3=regress */

    const uint8_t *ledger;
    size_t ledger_len;
    uint64_t ledger_generation;
    uint64_t ledger_declared;
    const uint8_t *topology;
    size_t topology_len;
    uint64_t topology_revision;
    uint64_t topology_declared;

    YudiGesLease lease;
    YudiGesCommit commit;
    YudiGesWriters writers;
    YudiGesFirmware firmware;
    YudiGesMemory memory;
    YudiGesDirectRead direct[YUDI_GES_DIRECT_COUNT];

    int fail_ledger, fail_topology, fail_lease;
    int fail_commit, fail_writers, fail_firmware, fail_memory;
    unsigned memory_calls;
    unsigned start_calls;
    int start_rc;
} Fake;

static void good(Fake *f)
{
    memset(f, 0, sizeof(*f));
    for (unsigned i = 0; i < YUDI_GES_SESSION_BYTES; ++i) {
        f->boot_uuid[i] = (uint8_t)(0x10u + i);
        f->memory_uuid[i] = f->boot_uuid[i];
    }
    f->boot_generation = 7;
    f->sequence = 100;
    f->ledger = (const uint8_t *)kLedger;
    f->ledger_len = sizeof(kLedger) - 1u;
    f->ledger_generation = 11;
    f->ledger_declared = yudi_ges_digest(kLedger, sizeof(kLedger) - 1u);
    f->topology = (const uint8_t *)kTopology;
    f->topology_len = sizeof(kTopology) - 1u;
    f->topology_revision = 0x2026u;
    f->topology_declared = yudi_ges_digest(kTopology, sizeof(kTopology) - 1u);

    f->lease.lease_id = 0x77u;
    f->lease.tcs_index = 1;
    f->lease.owner_epoch = 3;
    f->lease.cmd_status = 1;
    f->lease.cmd_status_valid = 1;

    f->commit.submitted = 2;
    f->commit.completed = 2;
    f->commit.transport_rc = 0;
    f->commit.cleanup_attempted = 1;
    f->commit.cleanup_complete = 1;
    f->commit.cleanup_rc = 0;
    f->commit.generation_before = 11;
    f->commit.generation_after = 11;

    f->writers.registered = 3;
    f->writers.unregistered = 0;
    f->writers.epoch = 5;

    f->firmware.payload_blocks = YUDI_GES_FW_PAYLOAD_BLOCKS;
    f->firmware.payload_bytes = YUDI_GES_FW_PAYLOAD_BYTES;
    f->firmware.prealloc_blocks = YUDI_GES_FW_PREALLOC_BLOCKS;
    f->firmware.barrier_done = 1;

    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i) {
        f->direct[i].mask = 0x1u;
        f->direct[i].expected = 0x1u;
        f->direct[i].observed = 0x1u;
        f->direct[i].read_sequence = 900u + i;
    }
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].mask = 0x8u;
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].expected = 0u;
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].observed = 0u;

    memcpy(f->memory.boot_session, f->memory_uuid, YUDI_GES_SESSION_BYTES);
    f->memory.owned = 1;
    f->start_rc = YUDI_GMU_OK;
}

static void set_memory_uuid(Fake *f, const uint8_t uuid[YUDI_GES_SESSION_BYTES])
{
    memcpy(f->memory_uuid, uuid, YUDI_GES_SESSION_BYTES);
    memcpy(f->memory.boot_session, uuid, YUDI_GES_SESSION_BYTES);
}

static int cb_boot(void *cookie, uint8_t out[YUDI_GES_SESSION_BYTES],
                   uint64_t *generation)
{
    Fake *f = (Fake *)cookie;

    ++f->boot_reads;
    if (f->fail_boot ||
        (f->fail_boot_at_read && f->boot_reads >= f->fail_boot_at_read))
        return -1;
    if (f->swap_boot_at_read && f->boot_reads == f->swap_boot_at_read)
        f->boot_uuid[0] ^= 0x5au;
    memcpy(out, f->boot_uuid, YUDI_GES_SESSION_BYTES);
    *generation = f->boot_generation;
    return 0;
}

static int cb_sequence(void *cookie, uint64_t *out)
{
    Fake *f = (Fake *)cookie;

    if (f->sequence_mode == 1) {
        /* freeze: repeat the current value */
    } else if (f->sequence_mode == 2) {
        f->sequence = 0;
    } else if (f->sequence_mode == 3) {
        if (f->sequence > 1) --f->sequence;
        else f->sequence = 0;
    } else {
        ++f->sequence;
    }
    *out = f->sequence;
    return 0;
}

static int cb_ledger(void *cookie, YudiGesSnapshot *out)
{
    Fake *f = (Fake *)cookie;
    if (f->fail_ledger) return -1;
    out->bytes = f->ledger;
    out->bytes_len = f->ledger_len;
    out->generation = f->ledger_generation;
    out->declared_digest = f->ledger_declared;
    return 0;
}

static int cb_topology(void *cookie, YudiGesSnapshot *out)
{
    Fake *f = (Fake *)cookie;
    if (f->fail_topology) return -1;
    out->bytes = f->topology;
    out->bytes_len = f->topology_len;
    out->generation = f->topology_revision;
    out->declared_digest = f->topology_declared;
    return 0;
}

static int cb_lease(void *cookie, YudiGesLease *out)
{
    Fake *f = (Fake *)cookie;
    if (f->fail_lease) return -1;
    *out = f->lease;
    return 0;
}

static int cb_commit(void *cookie, YudiGesCommit *out)
{
    Fake *f = (Fake *)cookie;
    if (f->fail_commit) return -1;
    *out = f->commit;
    return 0;
}

static int cb_writers(void *cookie, YudiGesWriters *out)
{
    Fake *f = (Fake *)cookie;
    if (f->fail_writers) return -1;
    *out = f->writers;
    return 0;
}

static int cb_direct(void *cookie, unsigned kind, YudiGesDirectRead *out)
{
    Fake *f = (Fake *)cookie;
    if (kind >= YUDI_GES_DIRECT_COUNT) return -1;
    *out = f->direct[kind];
    return 0;
}

static int cb_firmware(void *cookie, YudiGesFirmware *out)
{
    Fake *f = (Fake *)cookie;
    if (f->fail_firmware) return -1;
    *out = f->firmware;
    return 0;
}

static int cb_memory(void *cookie, YudiGesMemory *out)
{
    Fake *f = (Fake *)cookie;
    ++f->memory_calls;
    if (f->fail_memory) return -1;
    *out = f->memory;
    return 0;
}

static YudiGmuEvidenceSources sources(Fake *f)
{
    YudiGmuEvidenceSources s;

    memset(&s, 0, sizeof(s));
    s.cookie = f;
    s.boot_session = cb_boot;
    s.read_sequence = cb_sequence;
    s.ledger_snapshot = cb_ledger;
    s.topology_snapshot = cb_topology;
    s.lease_snapshot = cb_lease;
    s.commit_report = cb_commit;
    s.writer_registry = cb_writers;
    s.direct_read = cb_direct;
    s.firmware_report = cb_firmware;
    s.memory_session = cb_memory;
    return s;
}

/* Test-only check mirroring the production block reasons used by the host
 * fixture; the production XNU glue binds yudi_gmu_release_evidence_check(). */
static uint32_t test_release_check(const YudiGmuReleaseExpected *want,
                                   const YudiGmuReleaseEvidence *ev,
                                   YudiGmuStatus *out_status)
{
    uint32_t reason = YUDI_GMU_BLOCK_NONE;

    if (!ev || ev->struct_version != YUDI_GMU_RELEASE_EVIDENCE_VERSION ||
        ev->evidence_size != sizeof(*ev)) {
        reason = YUDI_GMU_BLOCK_ABI;
    } else if (!want || !want->session_id ||
               !want->boot_session_generation ||
               !want->minimum_read_sequence) {
        reason = YUDI_GMU_BLOCK_SESSION;
    } else if (!ev->session_id || ev->session_id != want->session_id ||
               !ev->boot_session_generation ||
               ev->boot_session_generation != want->boot_session_generation ||
               !ev->read_sequence ||
               ev->read_sequence < want->minimum_read_sequence ||
               ev->memory_session_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_SESSION;
    } else if (ev->writer_registry_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_WRITERS;
    } else if (!ev->lease_id) {
        reason = YUDI_GMU_BLOCK_WRITERS;
    } else if (ev->tcs_lease_state != YUDI_GMU_EVIDENCE_LEASED) {
        reason = YUDI_GMU_BLOCK_WRITERS;
    } else if (ev->ddr_state != YUDI_GMU_DDR_STATE_COMPLETE) {
        reason = YUDI_GMU_BLOCK_DDR;
    } else if (ev->transport_state != YUDI_GMU_TRANSPORT_COMPLETE) {
        reason = YUDI_GMU_BLOCK_TRANSPORT;
    } else if (ev->cleanup_state != YUDI_GMU_CLEANUP_COMPLETE) {
        reason = YUDI_GMU_BLOCK_CLEANUP;
    } else if (ev->pdc_aop_state != YUDI_GMU_EVIDENCE_VERIFIED ||
               ev->gbif_halt_state != YUDI_GMU_EVIDENCE_VERIFIED ||
               ev->clock_reset_state != YUDI_GMU_EVIDENCE_VERIFIED ||
               ev->smmu_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
    } else if (ev->firmware_prealloc_state != YUDI_GMU_EVIDENCE_VERIFIED) {
        reason = YUDI_GMU_BLOCK_FIRMWARE;
    }
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return reason;
}

static uint32_t fail_check(const YudiGmuReleaseExpected *want,
                           const YudiGmuReleaseEvidence *ev,
                           YudiGmuStatus *out_status)
{
    (void)want;
    (void)ev;
    if (out_status) *out_status = YUDI_GMU_PREREQUISITE;
    return YUDI_GMU_BLOCK_DDR;
}

static int fake_start_stage31(void *cookie,
                              const YudiGmuReleaseExpected *expected,
                              const YudiGmuReleaseEvidence *evidence,
                              unsigned poll_count, YudiGmuResult *out)
{
    Fake *f = (Fake *)cookie;

    ++f->start_calls;
    (void)expected;
    (void)evidence;
    (void)poll_count;
    if (f->start_rc == YUDI_GMU_OK && out) {
        out->stage = YUDI_GMU_STAGE_FW_INIT;
        out->cm3_release_attempted = 1;
        out->release_blocked = 0;
        out->release_reason = YUDI_GMU_BLOCK_NONE;
        out->fw_init_result = 0x100u;
        out->polls = 1;
    }
    return f->start_rc;
}

static void platform_init(YudiGmu31Platform *p, Fake *f)
{
    memset(p, 0, sizeof(*p));
    p->sources = sources(f);
    p->session_sources_independent = 1;
    p->boot_session_source = &f->boot_uuid;
    p->memory_session_source = &f->memory_uuid;
    p->prepare_status = YUDI_GMU_OK;
    p->prepared = 1;
    p->cm3_reset = 1;
    p->hfi_init = 0;
    p->device_poisoned = 0;
    p->release_check = test_release_check;
    p->start_stage31 = fake_start_stage31;
    p->start_cookie = f;
    p->poll_count = 100;
}

static void test_decision_matrix(void)
{
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 1, 1, 0, 0, 0) ==
          YUDI_GMU31_DECISION_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_ERR_SOURCE,
                                    YUDI_GES_BINDING_BOUND, 0, YUDI_GMU_OK,
                                    1, 1, 0, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_EMPTY, 0,
                                    YUDI_GMU_OK, 1, 1, 0, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, 2, 0, YUDI_GMU_OK, 1, 1, 0,
                                    0, 0) == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND,
                                    YUDI_GMU_BLOCK_SESSION, YUDI_GMU_OK, 1, 1,
                                    0, 0, 0) == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_PREREQUISITE, 1, 1, 0, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 0, 1, 0, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 1, 0, 0, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 1, 2, 0, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 1, 1, 1, 0, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 1, 1, 0, 1, 0) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(yudi_gmu31_decide_release(YUDI_GES_OK, YUDI_GES_BINDING_BOUND, 0,
                                    YUDI_GMU_OK, 1, 1, 0, 0, 1) ==
          YUDI_GMU31_DECISION_DO_NOT_CALL);
}

static void test_adapter_success(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    good(&f);
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_OK);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.decision == YUDI_GMU31_DECISION_CALL);
    CHECK(run.release_check_reason == YUDI_GMU_BLOCK_NONE);
    CHECK(run.start_stage31_calls == 1);
    CHECK(f.start_calls == 1);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.expected_session_valid == 1);
    CHECK(strstr(log, "gmu31 begin session=10111213-1415-1617-1819-"
                      "1a1b1c1d1e1f boot_session=10111213-1415-1617-1819-"
                      "1a1b1c1d1e1f") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=1") != NULL);
    CHECK(strstr(log, "gmu31 poison_detail device_poisoned=0 "
                      "collector_poisoned=0 collector_poison_reason=0 "
                      "tcs_index=1\n") != NULL);
    CHECK(strstr(log, "gmu31 fw_init rc=0 result=00000100 polls=1 "
                      "poisoned=0\n") != NULL);
}

static void expect_collector_failure(Fake *f, YudiGmu31Platform *p)
{
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    memset(&run, 0, sizeof(run));
    memset(log, 'x', sizeof(log));
    rc = yudi_gmu31_run(p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
    CHECK(run.collector_rc != YUDI_GES_OK);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f->start_calls == 0);
    CHECK(run.record.session_valid == 0);
    CHECK(run.emit_rc != YUDI_LOG31_OK);
    CHECK(run.log_len == 0);
    for (size_t i = 0; i < sizeof(log); ++i) CHECK(log[i] == '\0');
}

static void test_collector_failure_never_calls_start(void)
{
    Fake f;
    YudiGmu31Platform p;

    good(&f);
    f.fail_boot = 1;
    platform_init(&p, &f);
    expect_collector_failure(&f, &p);

    good(&f);
    f.fail_ledger = 1;
    platform_init(&p, &f);
    expect_collector_failure(&f, &p);

    good(&f);
    f.fail_writers = 1;
    platform_init(&p, &f);
    expect_collector_failure(&f, &p);

    good(&f);
    f.fail_commit = 1;
    platform_init(&p, &f);
    expect_collector_failure(&f, &p);

    good(&f);
    f.fail_memory = 1;
    platform_init(&p, &f);
    expect_collector_failure(&f, &p);
}

static void test_blocked_decision_does_not_start(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    /* Release check refuses: collector succeeded, no start hook call. */
    good(&f);
    platform_init(&p, &f);
    p.release_check = fail_check;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.release_check_reason == YUDI_GMU_BLOCK_DDR);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(run.record.session_valid == 1);
    CHECK(strstr(log, "gmu31 release attempted=0 blocked=1 "
                      "reason=00000008\n") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=1") != NULL);

    /* Missing release check fails closed with BLOCK_ABI. */
    good(&f);
    platform_init(&p, &f);
    p.release_check = NULL;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.release_check_reason == YUDI_GMU_BLOCK_ABI);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);

    /* Hardware preconditions refuse. */
    good(&f);
    platform_init(&p, &f);
    p.cm3_reset = 0;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);

    good(&f);
    platform_init(&p, &f);
    p.prepared = 0;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);

    good(&f);
    platform_init(&p, &f);
    p.hfi_init = 1;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    /* stage31 log refuses HFI_CTRL_INIT!=0, so no record is emitted. */
    CHECK(run.emit_rc != YUDI_LOG31_OK);
    CHECK(run.log_len == 0);
}

static void test_poison_domains_are_distinct(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    /* Device poison: collector succeeds, memory token cached, log emitted. */
    good(&f);
    platform_init(&p, &f);
    p.device_poisoned = 1;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.collector.poisoned == 0);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.poisoned == 1);
    CHECK(run.record.poison_detail_valid == 1);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(strstr(log, "gmu31 poison_detail device_poisoned=1 "
                      "collector_poisoned=0 collector_poison_reason=0 "
                      "tcs_index=1\n") != NULL);
    CHECK(strstr(log, "gmu31 fw_init rc=5 result=00000000 polls=0 "
                      "poisoned=1\n") != NULL);

    /* Collector poison after memory_session callback: boot re-read (3rd call)
     * fails, but the cached token is still available for the log. */
    good(&f);
    f.fail_boot_at_read = 3;
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
    CHECK(run.collector_rc == YUDI_GES_ERR_SOURCE);
    CHECK(run.collector.poisoned == 1);
    CHECK(run.collector.poison_reason == YUDI_GES_ERR_SOURCE);
    CHECK(f.memory_calls == 1);
    CHECK(run.memory_session_captured == 1);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.poisoned == 1);
    CHECK(run.record.collector_poisoned == 1);
    CHECK(run.record.device_poisoned == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(strstr(log, "gmu31 poison_detail device_poisoned=0 "
                      "collector_poisoned=1 collector_poison_reason=-2 "
                      "tcs_index=1\n") != NULL);
    CHECK(strstr(log, "poisoned=1") != NULL);

    /* Reusing the poisoned run must not launder the collector into a fresh
     * observation, even with healthy sources. */
    good(&f);
    platform_init(&p, &f);
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
    CHECK(run.collector_rc == YUDI_GES_ERR_POISONED);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
}

static void test_session_mismatch_independent_sources(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    char boot_text[37];
    char memory_text[37];
    uint8_t other[YUDI_GES_SESSION_BYTES];
    int rc;

    good(&f);
    memcpy(other, f.boot_uuid, sizeof(other));
    other[0] ^= 0xffu;
    set_memory_uuid(&f, other);
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.expected_session_valid == 1);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(strstr(log, "gmu31 evidence session_match=0") != NULL);
    CHECK(strstr(log, "session_match=1") == NULL);
    CHECK(yudi_gmu_log31_uuid(f.boot_uuid, boot_text) == YUDI_LOG31_OK);
    CHECK(yudi_gmu_log31_uuid(other, memory_text) == YUDI_LOG31_OK);
    CHECK(strstr(log, boot_text) != NULL);
    CHECK(strstr(log, memory_text) != NULL);
}

static void test_same_source_never_self_matches(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    /* Explicitly not independent. */
    good(&f);
    platform_init(&p, &f);
    p.session_sources_independent = 0;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_OK);
    CHECK(run.decision == YUDI_GMU31_DECISION_CALL);
    CHECK(run.start_stage31_calls == 1);
    CHECK(f.start_calls == 1);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(strstr(log, "boot_session=absent") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=0") != NULL);
    CHECK(strstr(log, "session_match=1") == NULL);
    CHECK(strstr(log, "session=10111213-1415-1617-1819-1a1b1c1d1e1f") !=
          NULL);

    /* Equal non-NULL source ids override an incorrectly set independent flag. */
    good(&f);
    platform_init(&p, &f);
    p.session_sources_independent = 1;
    p.boot_session_source = &f.boot_uuid;
    p.memory_session_source = &f.boot_uuid;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_OK);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(strstr(log, "boot_session=absent") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=0") != NULL);
    CHECK(strstr(log, "session_match=1") == NULL);
}

static void test_null_session_sources_fail_closed(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    /* Flag set but boot source id missing: not provably independent. */
    good(&f);
    platform_init(&p, &f);
    p.session_sources_independent = 1;
    p.boot_session_source = NULL;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_OK);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(strstr(log, "boot_session=absent") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=0") != NULL);
    CHECK(strstr(log, "session_match=1") == NULL);

    /* Flag set but memory source id missing: not provably independent. */
    good(&f);
    platform_init(&p, &f);
    p.session_sources_independent = 1;
    p.memory_session_source = NULL;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_OK);
    CHECK(run.record.session_valid == 1);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(strstr(log, "boot_session=absent") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=0") != NULL);
    CHECK(strstr(log, "session_match=1") == NULL);

    /* Both source ids missing: fail closed as well. */
    good(&f);
    platform_init(&p, &f);
    p.session_sources_independent = 1;
    p.boot_session_source = NULL;
    p.memory_session_source = NULL;
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_OK);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
    CHECK(strstr(log, "boot_session=absent") != NULL);
    CHECK(strstr(log, "gmu31 evidence session_match=0") != NULL);
    CHECK(strstr(log, "session_match=1") == NULL);
}

static void test_pre_callback_failure_never_fabricates_uuid(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    /* Collect fails before memory_session callback: writer registry error. */
    good(&f);
    f.fail_writers = 1;
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    memset(log, 'x', sizeof(log));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
    CHECK(run.binding.state == YUDI_GES_BINDING_BOUND);
    CHECK(run.expected_session_captured == 1);
    CHECK(run.memory_session_calls == 0);
    CHECK(run.memory_session_captured == 0);
    CHECK(f.memory_calls == 0);
    CHECK(run.record.session_valid == 0);
    CHECK(run.record.expected_session_valid == 0);
    for (unsigned i = 0; i < YUDI_GES_SESSION_BYTES; ++i)
        CHECK(run.record.session[i] == 0);
    CHECK(run.emit_rc == YUDI_LOG31_ERR_INPUT);
    CHECK(run.log_len == 0);
    for (size_t i = 0; i < sizeof(log); ++i) CHECK(log[i] == '\0');
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);

    /* memory_session callback fails: no token cached. */
    good(&f);
    f.fail_memory = 1;
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    memset(log, 'x', sizeof(log));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
    CHECK(f.memory_calls == 1);
    CHECK(run.memory_session_calls == 1);
    CHECK(run.memory_session_captured == 0);
    CHECK(run.record.session_valid == 0);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_ERR_INPUT);
    CHECK(run.log_len == 0);
    for (size_t i = 0; i < sizeof(log); ++i) CHECK(log[i] == '\0');

    /* All-zero token is never treated as a UUID. */
    good(&f);
    memset(f.memory.boot_session, 0, YUDI_GES_SESSION_BYTES);
    memset(f.memory_uuid, 0, YUDI_GES_SESSION_BYTES);
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    memset(log, 'x', sizeof(log));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.memory_session_captured == 0);
    CHECK(run.record.session_valid == 0);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_ERR_INPUT);
    CHECK(run.log_len == 0);
    for (size_t i = 0; i < sizeof(log); ++i) CHECK(log[i] == '\0');
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
}

static void clear_source_role(YudiGmuEvidenceSources *s, unsigned role)
{
    switch (role) {
    case 0: s->boot_session = NULL; break;
    case 1: s->read_sequence = NULL; break;
    case 2: s->ledger_snapshot = NULL; break;
    case 3: s->topology_snapshot = NULL; break;
    case 4: s->lease_snapshot = NULL; break;
    case 5: s->commit_report = NULL; break;
    case 6: s->writer_registry = NULL; break;
    case 7: s->direct_read = NULL; break;
    case 8: s->firmware_report = NULL; break;
    default: s->memory_session = NULL; break;
    }
}

/* Step 4: any of the 10 collector roles missing its producer must fail closed
 * (no zero/constant/fake fill, no start hook). */
static void test_step4_missing_roles_never_call_start(void)
{
    for (unsigned role = 0; role < 10; ++role) {
        Fake f;
        YudiGmu31Platform p;
        YudiGmu31Run run;
        char log[YUDI_LOG31_MIN_BYTES];
        int rc;

        good(&f);
        platform_init(&p, &f);
        clear_source_role(&p.sources, role);
        memset(&run, 0, sizeof(run));
        memset(log, 'x', sizeof(log));
        rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
        /* Adapter wrapping-layer behaviour: setup_wrapped_sources() always
         * installs a non-NULL wrap_direct, and the collector's direct_state()
         * maps a failing direct_read callback to UNKNOWN rather than a collect
         * error.  So a missing direct producer is blocked by the adapter with
         * collector_rc==OK and an emitted blocked log.  The raw collector's
         * NULL-direct ERR_INPUT contract is asserted separately in
         * test_yudi_gmu_evidence_source.c. */
        if (role == 7) {
            CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
            CHECK(run.collector_rc == YUDI_GES_OK);
            CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
            CHECK(run.start_stage31_calls == 0);
            CHECK(f.start_calls == 0);
            CHECK(run.evidence.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);
            CHECK(run.evidence.gbif_halt_state == YUDI_GMU_EVIDENCE_UNKNOWN);
            CHECK(run.evidence.clock_reset_state == YUDI_GMU_EVIDENCE_UNKNOWN);
            CHECK(run.evidence.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);
            CHECK(run.record.session_valid == 1);
            CHECK(run.record.expected_session_valid == 1);
            CHECK(run.emit_rc == YUDI_LOG31_OK);
            CHECK(run.log_len > 0);
            CHECK(strstr(log, "gmu31 preflight pdc_aop=0 gbif_halt=0 "
                              "clock_reset=0 smmu=0 ") != NULL);
            CHECK(strstr(log, "gmu31 release attempted=0 blocked=1 "
                              "reason=00000080") != NULL);
            CHECK(strstr(log, "boot_session=absent") == NULL);
            continue;
        }
        CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
        CHECK(run.collector_rc != YUDI_GES_OK);
        CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
        CHECK(run.start_stage31_calls == 0);
        CHECK(f.start_calls == 0);
        CHECK(run.record.session_valid == 0);
        CHECK(run.record.expected_session_valid == 0);
        CHECK(run.emit_rc != YUDI_LOG31_OK);
        CHECK(run.log_len == 0);
        for (size_t i = 0; i < sizeof(log); ++i) CHECK(log[i] == '\0');
    }
}

/* Step 4: zero-valued producers must degrade to UNKNOWN/NOT_RUN, never to
 * VERIFIED/COMPLETE and never to a start hook call. */
static void test_step4_zero_producers_never_start(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    /* Zero commit report: NOT_RUN, not COMPLETE. */
    good(&f);
    memset(&f.commit, 0, sizeof(f.commit));
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.evidence.transport_state == YUDI_GMU_TRANSPORT_NOT_RUN);
    CHECK(run.evidence.cleanup_state == YUDI_GMU_CLEANUP_NOT_RUN);
    CHECK(run.evidence.ddr_state == YUDI_GMU_DDR_STATE_NOT_RUN);
    CHECK(run.evidence.transport_state != YUDI_GMU_TRANSPORT_COMPLETE);
    CHECK(run.evidence.ddr_state != YUDI_GMU_DDR_STATE_COMPLETE);
    CHECK(run.evidence.generation_before == run.evidence.software_ledger_generation);
    CHECK(run.evidence.generation_after == run.evidence.software_ledger_generation);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);

    /* Zero writer census: UNKNOWN, not verified. */
    good(&f);
    memset(&f.writers, 0, sizeof(f.writers));
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.evidence.writer_registry_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);

    /* Zero firmware report: UNKNOWN. */
    good(&f);
    memset(&f.firmware, 0, sizeof(f.firmware));
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.evidence.firmware_prealloc_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);

    /* Zero direct readbacks: all four kinds UNKNOWN. */
    good(&f);
    memset(f.direct, 0, sizeof(f.direct));
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.evidence.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.evidence.gbif_halt_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.evidence.clock_reset_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.evidence.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);

    /* Zero memory token: UNKNOWN; no UUID fabricated and no log emitted. */
    good(&f);
    memset(&f.memory, 0, sizeof(f.memory));
    memset(f.memory_uuid, 0, sizeof(f.memory_uuid));
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    memset(log, 'x', sizeof(log));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.evidence.memory_session_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(run.memory_session_captured == 0);
    CHECK(run.record.session_valid == 0);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc == YUDI_LOG31_ERR_INPUT);
    CHECK(run.log_len == 0);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
}

/* Step 4: sequence 0, repeated or regressed must never look fresh; direct
 * readbacks with sequence 0/at binding must remain UNKNOWN. */
static void test_step4_nonmonotonic_sequence_fails_closed(void)
{
    for (unsigned mode = 1; mode <= 3; ++mode) {
        Fake f;
        YudiGmu31Platform p;
        YudiGmu31Run run;
        char log[YUDI_LOG31_MIN_BYTES];
        int rc;

        good(&f);
        f.sequence_mode = (int)mode;
        platform_init(&p, &f);
        memset(&run, 0, sizeof(run));
        memset(log, 'x', sizeof(log));
        rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
        CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
        CHECK(run.collector_rc ==
              (mode == 2 ? YUDI_GES_ERR_WILDCARD : YUDI_GES_ERR_SEQUENCE));
        CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
        CHECK(run.start_stage31_calls == 0);
        CHECK(f.start_calls == 0);
        CHECK(run.emit_rc != YUDI_LOG31_OK);
        CHECK(run.log_len == 0);
    }

    {
        Fake f;
        YudiGmu31Platform p;
        YudiGmu31Run run;
        char log[YUDI_LOG31_MIN_BYTES];
        int rc;

        good(&f);
        for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
            f.direct[i].read_sequence = 0;
        platform_init(&p, &f);
        memset(&run, 0, sizeof(run));
        rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
        CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
        CHECK(run.collector_rc == YUDI_GES_OK);
        CHECK(run.evidence.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);
        CHECK(run.evidence.gbif_halt_state == YUDI_GMU_EVIDENCE_UNKNOWN);
        CHECK(run.evidence.clock_reset_state == YUDI_GMU_EVIDENCE_UNKNOWN);
        CHECK(run.evidence.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);
        CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
        CHECK(run.start_stage31_calls == 0);
        CHECK(f.start_calls == 0);
    }
}

/* Step 4: commit_report never run (all zero) stays NOT_RUN, never COMPLETE. */
static void test_step4_commit_not_run_never_complete(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    good(&f);
    memset(&f.commit, 0, sizeof(f.commit));
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_BLOCKED);
    CHECK(run.collector_rc == YUDI_GES_OK);
    CHECK(run.evidence.transport_state == YUDI_GMU_TRANSPORT_NOT_RUN);
    CHECK(run.evidence.cleanup_state == YUDI_GMU_CLEANUP_NOT_RUN);
    CHECK(run.evidence.ddr_state == YUDI_GMU_DDR_STATE_NOT_RUN);
    CHECK(run.evidence.transport_state != YUDI_GMU_TRANSPORT_COMPLETE);
    CHECK(run.evidence.ddr_state != YUDI_GMU_DDR_STATE_COMPLETE);
    CHECK(run.release_check_reason != YUDI_GMU_BLOCK_NONE);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(run.emit_rc == YUDI_LOG31_OK);
}

/* Step 4: boot source changing between bind and collect fails closed. */
static void test_step4_source_swap_fails_closed(void)
{
    Fake f;
    YudiGmu31Platform p;
    YudiGmu31Run run;
    char log[YUDI_LOG31_MIN_BYTES];
    int rc;

    good(&f);
    f.swap_boot_at_read = 2;
    platform_init(&p, &f);
    memset(&run, 0, sizeof(run));
    memset(log, 'x', sizeof(log));
    rc = yudi_gmu31_run(&p, &run, log, sizeof(log));
    CHECK(rc == YUDI_GMU31_ERR_COLLECTOR);
    CHECK(run.collector_rc == YUDI_GES_ERR_DIGEST);
    CHECK(run.decision == YUDI_GMU31_DECISION_DO_NOT_CALL);
    CHECK(run.start_stage31_calls == 0);
    CHECK(f.start_calls == 0);
    CHECK(run.record.session_valid == 0);
    CHECK(run.record.expected_session_valid == 0);
    CHECK(run.emit_rc != YUDI_LOG31_OK);
    CHECK(run.log_len == 0);
}

static void test_stage31_write_gate(void)
{
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 0) == 1);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 1) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 2) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_SYSRESET, 0xffffffffu) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_CTRL_INIT, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_CM3_FW_INIT_RESULT, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GMU,
          YUDI_GMU_HFI_QTBL_ADDR, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GPU,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_GPU,
          YUDI_GPU_GBIF_HALT, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_CX_MISC,
          YUDI_GPU_CX_MISC_TCM_RET_CNTL, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_RSCC,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_PDC,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
    CHECK(yudi_gmu_platform_stage31_write_allowed(YUDI_GMU_WINDOW_COUNT,
          YUDI_GMU_CM3_SYSRESET, 0) == 0);
}

int main(void)
{
    test_decision_matrix();
    test_adapter_success();
    test_collector_failure_never_calls_start();
    test_blocked_decision_does_not_start();
    test_poison_domains_are_distinct();
    test_session_mismatch_independent_sources();
    test_same_source_never_self_matches();
    test_null_session_sources_fail_closed();
    test_pre_callback_failure_never_fabricates_uuid();
    test_step4_missing_roles_never_call_start();
    test_step4_zero_producers_never_start();
    test_step4_nonmonotonic_sequence_fails_closed();
    test_step4_commit_not_run_never_complete();
    test_step4_source_swap_fails_closed();
    test_stage31_write_gate();
    puts("PASS: yudi gmu31 XNU adapter/decision core and stage31 write gate");
    return 0;
}
