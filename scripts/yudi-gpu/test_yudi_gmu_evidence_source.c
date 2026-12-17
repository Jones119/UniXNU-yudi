/* Host tests for the stage31 platform evidence source binding.  No hardware,
 * no MMIO, no ICC/RPMh: every source is a fake callback. */
#include "yudi_gmu_evidence_source.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static const char kLedger[] = "ledger-g11:gpu,display,keyboard,ufs";
static const char kTopology[] = "topology-v1:gpucc=0x3d90000,nodes=12,paths=31";

typedef struct {
    uint8_t uuid[16];
    uint64_t boot_generation;
    uint64_t sequence;
    unsigned freeze_sequence;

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
    int direct_fail[YUDI_GES_DIRECT_COUNT];

    int fail_boot, fail_ledger, fail_topology, fail_lease;
    int fail_commit, fail_writers, fail_firmware, fail_memory;
    /* Simulates the lease being released between verify() and the collect-time
     * lease read; 1-based read counter. */
    unsigned lease_reads;
    unsigned lose_lease_at_read;
    /* Simulates the lease moving to another TCS between verify() and the
     * collect-time lease read. */
    unsigned move_tcs_at_read;
    /* Simulates the ledger moving between verify() and the collect-time
     * re-read: the generation advances from this read on. */
    unsigned ledger_reads;
    unsigned churn_ledger_at_read;
    /* Simulates the boot UUID changing while the boot generation stays put;
     * 1-based boot read counter. */
    unsigned boot_reads;
    unsigned swap_uuid_at_read;
} Fake;

static void good(Fake *f)
{
    memset(f, 0, sizeof(*f));
    for (unsigned i = 0; i < 16; ++i) f->uuid[i] = (uint8_t)(0x10u + i);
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
    f->lease.cmd_status = 1; /* COMPLETE: never treated as global completion */
    f->lease.cmd_status_valid = 1;

    f->commit.submitted = 2;
    f->commit.completed = 2;
    f->commit.retained = 0;
    f->commit.timed_out = 0;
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
    /* A cleared GBIF halt is a legitimate zero, because mask != 0. */
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].mask = 0x8u;
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].expected = 0u;
    f->direct[YUDI_GES_DIRECT_GBIF_HALT].observed = 0u;
}

static int cb_boot(void *cookie, uint8_t out[YUDI_GES_SESSION_BYTES],
                   uint64_t *generation)
{
    Fake *f = cookie;

    if (f->fail_boot) return -1;
    ++f->boot_reads;
    if (f->swap_uuid_at_read && f->boot_reads >= f->swap_uuid_at_read) {
        for (unsigned i = 0; i < YUDI_GES_SESSION_BYTES; ++i)
            f->uuid[i] = (uint8_t)(f->uuid[i] ^ 0x5au);
    }
    for (unsigned i = 0; i < YUDI_GES_SESSION_BYTES; ++i) out[i] = f->uuid[i];
    *generation = f->boot_generation;
    return 0;
}

static int cb_sequence(void *cookie, uint64_t *out)
{
    Fake *f = cookie;
    if (!f->freeze_sequence) ++f->sequence;
    *out = f->sequence;
    return 0;
}

static int cb_ledger(void *cookie, YudiGesSnapshot *out)
{
    Fake *f = cookie;
    if (f->fail_ledger) return -1;
    ++f->ledger_reads;
    if (f->churn_ledger_at_read && f->ledger_reads >= f->churn_ledger_at_read)
        ++f->ledger_generation;
    out->bytes = f->ledger;
    out->bytes_len = f->ledger_len;
    out->generation = f->ledger_generation;
    out->declared_digest = f->ledger_declared;
    return 0;
}

static int cb_topology(void *cookie, YudiGesSnapshot *out)
{
    Fake *f = cookie;
    if (f->fail_topology) return -1;
    out->bytes = f->topology;
    out->bytes_len = f->topology_len;
    out->generation = f->topology_revision;
    out->declared_digest = f->topology_declared;
    return 0;
}

static int cb_lease(void *cookie, YudiGesLease *out)
{
    Fake *f = cookie;
    if (f->fail_lease) return -1;
    *out = f->lease;
    ++f->lease_reads;
    if (f->lose_lease_at_read && f->lease_reads >= f->lose_lease_at_read)
        out->owner_epoch = 0;
    if (f->move_tcs_at_read && f->lease_reads >= f->move_tcs_at_read)
        out->tcs_index += 2u;
    return 0;
}

static int cb_commit(void *cookie, YudiGesCommit *out)
{
    Fake *f = cookie;
    if (f->fail_commit) return -1;
    *out = f->commit;
    return 0;
}

static int cb_writers(void *cookie, YudiGesWriters *out)
{
    Fake *f = cookie;
    if (f->fail_writers) return -1;
    *out = f->writers;
    return 0;
}

static int cb_direct(void *cookie, unsigned kind, YudiGesDirectRead *out)
{
    Fake *f = cookie;
    if (kind >= YUDI_GES_DIRECT_COUNT || f->direct_fail[kind]) return -1;
    *out = f->direct[kind];
    return 0;
}

static int cb_firmware(void *cookie, YudiGesFirmware *out)
{
    Fake *f = cookie;
    if (f->fail_firmware) return -1;
    *out = f->firmware;
    return 0;
}

static int cb_memory(void *cookie, YudiGesMemory *out)
{
    Fake *f = cookie;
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

/* Convenience: fresh collector instance.  A poisoned instance is never reused
 * implicitly; the poison-bypass test calls yudi_ges_collector_init() directly. */
static void fresh(YudiGmuEvidenceCollector *c)
{
    memset(c, 0, sizeof(*c));
    CHECK(yudi_ges_collector_init(c) == YUDI_GES_OK);
}

/* Convenience: fresh collector + fresh good sources + bind.  The memory
 * session reports the platform boot token (the same 16 bytes the platform
 * returns), never a derived digest. */
static void bound(Fake *f, YudiGmuEvidenceCollector *c,
                  YudiGmuEvidenceBinding *b)
{
    YudiGmuEvidenceSources s;
    good(f);
    fresh(c);
    s = sources(f);
    CHECK(yudi_ges_bind(c, &s, b) == YUDI_GES_OK);
    CHECK(b->state == YUDI_GES_BINDING_BOUND);
    memcpy(f->memory.boot_session, f->uuid, YUDI_GES_SESSION_BYTES);
    f->memory.owned = 1;
}

static void test_bind_derives_every_expected_field(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;

    bound(&f, &c, &b);
    s = sources(&f);
    CHECK(b.schema_version == YUDI_GES_SCHEMA_VERSION);
    CHECK(b.source_mask == YUDI_GES_SRC_BINDING);
    CHECK(b.boot_digest && b.ledger_digest && b.topology_digest);
    CHECK(b.ledger_digest == yudi_ges_digest(kLedger, sizeof(kLedger) - 1u));
    CHECK(b.topology_digest == yudi_ges_digest(kTopology, sizeof(kTopology) - 1u));
    CHECK(b.lease_id == f.lease.lease_id);
    CHECK(b.receipt != 0);
    CHECK(b.expected.session_id == b.boot_digest);
    CHECK(b.expected.boot_session_generation == f.boot_generation);
    CHECK(b.expected.software_ledger_generation == f.ledger_generation);
    CHECK(b.expected.topology_revision == f.topology_revision);
    CHECK(b.expected.minimum_read_sequence == b.sequence);
    CHECK(b.sequence > 0);
    CHECK(c.binds == 1);

    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_OK);
    CHECK(c.last_sequence > b.sequence);

    /* A second binding re-derives the same identity with a newer minimum
     * sequence; nothing is copied from the first binding. */
    {
        YudiGmuEvidenceBinding again;
        CHECK(yudi_ges_bind(&c, &s, &again) == YUDI_GES_OK);
        CHECK(again.expected.session_id == b.expected.session_id);
        CHECK(again.expected.boot_session_generation ==
              b.expected.boot_session_generation);
        CHECK(again.expected.software_ledger_generation ==
              b.expected.software_ledger_generation);
        CHECK(again.expected.topology_revision == b.expected.topology_revision);
        CHECK(again.expected.minimum_read_sequence > b.expected.minimum_read_sequence);
        CHECK(again.receipt != b.receipt);
    }
}

static void test_caller_supplied_expected_is_rejected(void)
{
    /* Each mutation models a caller typing one "independent" value. */
    for (unsigned field = 0; field < 5; ++field) {
        Fake f;
        YudiGmuEvidenceCollector c;
        YudiGmuEvidenceBinding b;
        YudiGmuEvidenceBinding edited;
        YudiGmuEvidenceSources s;

        bound(&f, &c, &b);
        s = sources(&f);
        edited = b;
        switch (field) {
        case 0: edited.expected.session_id++; break;
        case 1: edited.expected.boot_session_generation++; break;
        case 2: edited.expected.minimum_read_sequence++; break;
        case 3: edited.expected.software_ledger_generation++; break;
        default: edited.expected.topology_revision++; break;
        }
        CHECK(yudi_ges_verify(&c, &s, &edited) == YUDI_GES_ERR_DIGEST);
        CHECK(c.poisoned == 1 && c.poison_reason == YUDI_GES_ERR_DIGEST);
    }

    /* A fully caller-typed binding (typed expected, no receipt) is refused. */
    {
        Fake f;
        YudiGmuEvidenceCollector c;
        YudiGmuEvidenceBinding typed;
        YudiGmuEvidenceSources s;

        good(&f);
        fresh(&c);
        s = sources(&f);
        memset(&typed, 0, sizeof(typed));
        typed.schema_version = YUDI_GES_SCHEMA_VERSION;
        typed.state = YUDI_GES_BINDING_BOUND;
        typed.source_mask = YUDI_GES_SRC_BINDING;
        typed.expected.session_id = 0x1234;
        typed.expected.boot_session_generation = 1;
        typed.expected.minimum_read_sequence = 1;
        typed.expected.software_ledger_generation = 1;
        typed.expected.topology_revision = 1;
        CHECK(yudi_ges_verify(&c, &s, &typed) == YUDI_GES_ERR_DIGEST);
    }
}

static void test_hardcoded_digest_is_rejected(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;

    /* A literal that is not this snapshot's hash. */
    good(&f);
    f.ledger_declared = 0xdeadbeefull;
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_DIGEST);
    CHECK(c.poisoned == 1);

    /* A digest copied from a different snapshot also fails. */
    good(&f);
    f.topology_declared = yudi_ges_digest(kLedger, sizeof(kLedger) - 1u);
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_DIGEST);

    /* The honest recomputed digest is accepted. */
    good(&f);
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_OK);
}

static void test_all_zero_values_are_not_wildcards(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    static const uint8_t zeros[32] = {0};

    good(&f);
    memset(f.uuid, 0, sizeof(f.uuid));
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    good(&f);
    f.boot_generation = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    good(&f);
    f.ledger_generation = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    good(&f);
    f.topology_revision = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    /* All-zero snapshot bytes, with a correct digest over those zeros. */
    good(&f);
    f.ledger = zeros;
    f.ledger_len = sizeof(zeros);
    f.ledger_declared = yudi_ges_digest(zeros, sizeof(zeros));
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    good(&f);
    f.ledger_len = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    /* Zero declared digest is not "unset, accept anything". */
    good(&f);
    f.ledger_declared = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_DIGEST);

    good(&f);
    f.lease.lease_id = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);

    /* A lease that exists but is not held is not bindable evidence. */
    good(&f);
    f.lease.owner_epoch = 0;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_SOURCE);

    /* mask==0 would match every readback: the collector reports UNKNOWN. */
    {
        YudiGmuReleaseEvidence ev;
        bound(&f, &c, &b);
        f.direct[YUDI_GES_DIRECT_PDC_AOP].mask = 0;
        f.direct[YUDI_GES_DIRECT_PDC_AOP].expected = 0;
        f.direct[YUDI_GES_DIRECT_PDC_AOP].observed = 0;
        CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
        CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    }

    /* An expected value outside its own mask is also not evidence. */
    {
        YudiGmuReleaseEvidence ev;
        bound(&f, &c, &b);
        f.direct[YUDI_GES_DIRECT_SMMU].mask = 0x3u;
        f.direct[YUDI_GES_DIRECT_SMMU].expected = 0x4u;
        f.direct[YUDI_GES_DIRECT_SMMU].observed = 0x4u;
        CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
        CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    }
}

static void test_read_sequence_must_be_monotonic(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;

    /* A repeated sequence is a replayed observation. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.freeze_sequence = 1;
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_ERR_SEQUENCE);
    CHECK(c.poisoned == 1 && c.poison_reason == YUDI_GES_ERR_SEQUENCE);

    /* A regression is stale. */
    good(&f);
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_OK);
    f.sequence = b.sequence - 1u;
    f.freeze_sequence = 1;
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_ERR_SEQUENCE);

    /* Zero is not "no observation yet". */
    good(&f);
    f.sequence = 0;
    f.freeze_sequence = 1;
    fresh(&c);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_WILDCARD);
}

static void test_states_are_never_declared_by_the_caller(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    /* The fully consistent platform yields VERIFIED everywhere. */
    bound(&f, &c, &b);
    s = sources(&f);
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.struct_version == YUDI_GMU_RELEASE_EVIDENCE_VERSION);
    CHECK(ev.evidence_size == sizeof(ev));
    CHECK(ev.session_id == b.expected.session_id);
    CHECK(ev.boot_session_generation == b.expected.boot_session_generation);
    CHECK(ev.read_sequence == c.last_sequence);
    CHECK(ev.software_ledger_generation == b.expected.software_ledger_generation);
    CHECK(ev.observed_software_generation == ev.software_ledger_generation);
    CHECK(ev.topology_revision == b.expected.topology_revision);
    CHECK(ev.lease_id == b.lease_id);
    CHECK(ev.writer_registry_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.tcs_lease_state == YUDI_GMU_EVIDENCE_LEASED);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_COMPLETE);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_COMPLETE);
    CHECK(ev.cleanup_state == YUDI_GMU_CLEANUP_COMPLETE);
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.gbif_halt_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.clock_reset_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.firmware_prealloc_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.generation_before == ev.software_ledger_generation);
    CHECK(ev.generation_after == ev.software_ledger_generation);

    /* Each single disagreement must degrade to UNKNOWN, never VERIFIED. */
    struct Case { const char *name; int which; };
    static const struct Case cases[] = {
        {"direct_read_fails", 0},
        {"direct_value_mismatch", 1},
        {"writer_registry_open", 2},
        {"writer_registry_unpublished", 3},
        {"firmware_shape", 4},
        {"memory_not_owned", 5},
        {"memory_other_boot", 6},
        {"lease_not_owned", 7},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        bound(&f, &c, &b);
        s = sources(&f);
        switch (cases[i].which) {
        case 0: f.direct_fail[YUDI_GES_DIRECT_CLOCK_RESET] = 1; break;
        case 1: f.direct[YUDI_GES_DIRECT_SMMU].observed = 0; break;
        case 2: f.writers.unregistered = 1; break;
        case 3: f.writers.epoch = 0; break;
        case 4: f.firmware.payload_blocks = 3; break;
        case 5: f.memory.owned = 0; break;
        case 6: f.memory.boot_session[0] ^= 1u; break;
        default:
            /* The lease is only lost between verify() and the collect-time
             * read (bind=1, verify=2, collect=3): the state must degrade. */
            f.lose_lease_at_read = 3;
            break;
        }
        CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
        switch (cases[i].which) {
        case 0: CHECK(ev.clock_reset_state == YUDI_GMU_EVIDENCE_UNKNOWN); break;
        case 1: CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN); break;
        case 2:
        case 3: CHECK(ev.writer_registry_state == YUDI_GMU_EVIDENCE_UNKNOWN); break;
        case 4:
            CHECK(ev.firmware_prealloc_state == YUDI_GMU_EVIDENCE_UNKNOWN); break;
        case 5:
        case 6: CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_UNKNOWN); break;
        default: CHECK(ev.tcs_lease_state == YUDI_GMU_EVIDENCE_UNKNOWN); break;
        }
        CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_VERIFIED);
    }
}

static void test_tcs_complete_is_not_ddr_complete(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    /* Lease held and CMD_STATUS COMPLETE, but the transport only sent part of
     * the request: DDR must stay PENDING. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.completed = 1;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_PARTIAL);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_PENDING);
    CHECK(ev.tcs_lease_state == YUDI_GMU_EVIDENCE_LEASED);

    /* Transport complete but cleanup unproven: still not a DDR completion. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.cleanup_complete = 0;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_COMPLETE);
    CHECK(ev.cleanup_state == YUDI_GMU_CLEANUP_UNKNOWN);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_PENDING);

    /* Retained resources after a failure. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.retained = 1;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_RETAINED);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_FAILED);

    /* A timeout with an unproven completion. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.timed_out = 1;
    f.commit.completed = 0;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_TIMEOUT);

    /* A deterministic pre-submit refusal stays retryable. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.submitted = 0;
    f.commit.completed = 0;
    f.commit.cleanup_attempted = 0;
    f.commit.cleanup_complete = 0;
    f.commit.transport_rc = -5;
    f.commit.generation_before = 0;
    f.commit.generation_after = 0;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_FAILED);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_REJECTED);
    CHECK(ev.cleanup_state == YUDI_GMU_CLEANUP_NOT_RUN);
    CHECK(ev.generation_before == ev.software_ledger_generation);
    CHECK(ev.generation_after == ev.software_ledger_generation);
}

static void test_generation_and_lease_churn_fail_closed(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    bound(&f, &c, &b);
    s = sources(&f);
    f.ledger_generation = 12;
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_ERR_GENERATION);
    CHECK(c.poisoned == 1 && c.poison_reason == YUDI_GES_ERR_GENERATION);

    bound(&f, &c, &b);
    s = sources(&f);
    f.topology_revision = 0x2027u;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);

    bound(&f, &c, &b);
    s = sources(&f);
    f.lease.lease_id = 0x78u;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);

    /* A ledger edge that does not match the current generation is churn. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.generation_before = 10;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);
}

/* M2: the memory session is bound to the platform boot token, not to the
 * internally derived session digest.  A real backend returns its own 16-byte
 * token, so requiring the digest would block every wired release. */
static void test_memory_session_binds_platform_boot_token(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    /* The platform token itself is VERIFIED. */
    bound(&f, &c, &b);
    s = sources(&f);
    CHECK(!memcmp(f.memory.boot_session, f.uuid, YUDI_GES_SESSION_BYTES));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_VERIFIED);

    /* The derived digest is NOT a platform token and must not pass. */
    bound(&f, &c, &b);
    s = sources(&f);
    memset(f.memory.boot_session, 0, YUDI_GES_SESSION_BYTES);
    memcpy(f.memory.boot_session, &b.expected.session_id, sizeof(uint64_t));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    /* Another boot's token, or an unowned session, is not evidence. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.memory.boot_session[15] ^= 0xffu;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    bound(&f, &c, &b);
    s = sources(&f);
    f.memory.owned = 0;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_UNKNOWN);
}

/* M3: a DIRECT readback taken at or before the binding sequence is a replay. */
static void test_direct_read_sequence_must_exceed_binding(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    /* Earlier than the binding, at the binding, and zero all degrade. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.direct[YUDI_GES_DIRECT_PDC_AOP].read_sequence = 1u;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    bound(&f, &c, &b);
    s = sources(&f);
    f.direct[YUDI_GES_DIRECT_GBIF_HALT].read_sequence = b.sequence;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.gbif_halt_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    bound(&f, &c, &b);
    s = sources(&f);
    f.direct[YUDI_GES_DIRECT_SMMU].read_sequence = 0u;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    /* One past the binding is current. */
    bound(&f, &c, &b);
    s = sources(&f);
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
        f.direct[i].read_sequence = b.sequence + 1u;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.gbif_halt_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.clock_reset_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_VERIFIED);
}

/* N1: the platform counter is 64-bit.  A 32-bit field would truncate
 * 0x100000005 to 5 and report every current read as a stale replay, which
 * blocks stage31 forever. */
static void test_direct_sequence_beyond_32_bits(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    good(&f);
    f.sequence = 0x100000004ULL;
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_OK);
    CHECK(b.sequence > 0xffffffffULL);

    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
        f.direct[i].read_sequence = b.sequence + 1u;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.gbif_halt_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.clock_reset_state == YUDI_GMU_EVIDENCE_VERIFIED);
    CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_VERIFIED);

    /* A truncated 32-bit counter is below the binding: still a replay. */
    good(&f);
    f.sequence = 0x100000004ULL;
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_OK);
    for (unsigned i = 0; i < YUDI_GES_DIRECT_COUNT; ++i)
        f.direct[i].read_sequence = 0xffffffffULL;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);
}

/* N2: a same-generation UUID swap must not let the memory read pass as
 * VERIFIED against a session the rest of the evidence was not bound to. */
static void test_same_generation_uuid_swap_is_rejected(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    good(&f);
    bound(&f, &c, &b);
    s = sources(&f);
    /* bind reads boot first and verify reads it again; the memory block is the
     * third read.  The generation never moves. */
    f.swap_uuid_at_read = 3;
    /* A real backend would hand over the swapped token, which is exactly the
     * case that used to come out VERIFIED. */
    for (unsigned i = 0; i < YUDI_GES_SESSION_BYTES; ++i)
        f.memory.boot_session[i] = (uint8_t)(f.uuid[i] ^ 0x5au);
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);
    CHECK(c.poisoned == 1);
}

static void test_boot_generation_churn(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    YudiGmuReleaseEvidence ev;

    bound(&f, &c, &b);
    s = sources(&f);
    f.boot_generation++;
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_ERR_GENERATION);
    CHECK(c.poisoned == 1);

    bound(&f, &c, &b);
    s = sources(&f);
    f.boot_generation++;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);
}

/* The collect-time re-read must independently confirm the ledger; a change
 * after verify() is churn, not a fresh observation. */
static void test_collect_second_read_detects_ledger_churn(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    YudiGmuReleaseEvidence ev;

    bound(&f, &c, &b);
    s = sources(&f);
    /* bind=read1, verify=read2, collect re-read=read3 */
    f.churn_ledger_at_read = 3;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);
    CHECK(c.poisoned == 1 && c.poison_reason == YUDI_GES_ERR_GENERATION);

    /* A churn that only affects the verify read is also caught. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.churn_ledger_at_read = 2;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);
}

static void test_commit_count_inconsistency(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    /* More completions than sends is contradictory: never COMPLETE. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.commit.submitted = 1;
    f.commit.completed = 2;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_FAILED);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_FAILED);
}

static void test_lease_tcs_migration(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    YudiGmuReleaseEvidence ev;

    bound(&f, &c, &b);
    CHECK(b.tcs_index == f.lease.tcs_index);
    s = sources(&f);
    f.lease.tcs_index = 2;
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_ERR_GENERATION);
    CHECK(c.poisoned == 1);

    bound(&f, &c, &b);
    s = sources(&f);
    f.lease.tcs_index = 3;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);

    /* Migrating only between verify() and the collect-time read is also
     * caught by the collect-side comparison. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.move_tcs_at_read = 3;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_GENERATION);
}

static void test_empty_writer_census_is_not_verified(void)
{
    YudiGmuReleaseEvidence ev;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    Fake f;

    /* A published but empty census has no writer on the shared lock entry. */
    bound(&f, &c, &b);
    s = sources(&f);
    f.writers.registered = 0;
    f.writers.unregistered = 0;
    f.writers.epoch = 5;
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.writer_registry_state == YUDI_GMU_EVIDENCE_UNKNOWN);
}

static void test_poison_cannot_be_bypassed(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    YudiGmuReleaseEvidence ev;

    good(&f);
    f.ledger_declared = 1;
    fresh(&c);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_DIGEST);
    CHECK(c.poisoned == 1);
    /* Re-init must not clear a torn observation. */
    CHECK(yudi_ges_collector_init(&c) == YUDI_GES_ERR_POISONED);
    CHECK(c.poisoned == 1);
    /* Fixed sources still cannot release this instance. */
    good(&f);
    s = sources(&f);
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_POISONED);
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_ERR_POISONED);
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_POISONED);

    /* Wiring errors are not poisoned: nothing was observed. */
    fresh(&c);
    CHECK(yudi_ges_bind(&c, NULL, &b) == YUDI_GES_ERR_INPUT);
    CHECK(c.poisoned == 0);
    {
        YudiGmuEvidenceSources partial = s;
        uint64_t sequence_before = c.last_sequence;
        partial.writer_registry = NULL;
        CHECK(yudi_ges_collect(&c, &partial, &b, &ev) == YUDI_GES_ERR_INPUT);
        CHECK(c.poisoned == 0);
        /* A wiring error must not consume a read sequence first. */
        CHECK(c.last_sequence == sequence_before);
    }
    CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_OK);
}

static void test_binding_abi_and_digest(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceBinding bad;
    YudiGmuEvidenceSources s;
    YudiGmuReleaseEvidence ev;

    bound(&f, &c, &b);
    s = sources(&f);
    bad = b;
    bad.schema_version++;
    CHECK(yudi_ges_verify(&c, &s, &bad) == YUDI_GES_ERR_INPUT);
    bad = b;
    bad.state = YUDI_GES_BINDING_EMPTY;
    CHECK(yudi_ges_verify(&c, &s, &bad) == YUDI_GES_ERR_INPUT);
    bad = b;
    bad.source_mask = YUDI_GES_SRC_ALL;
    CHECK(yudi_ges_verify(&c, &s, &bad) == YUDI_GES_ERR_INPUT);
    CHECK(yudi_ges_verify(&c, &s, NULL) == YUDI_GES_ERR_INPUT);
    CHECK(yudi_ges_collect(&c, &s, NULL, &ev) == YUDI_GES_ERR_INPUT);
    CHECK(c.poisoned == 0);

    CHECK(yudi_ges_digest(kLedger, sizeof(kLedger) - 1u) ==
          yudi_ges_digest(kLedger, sizeof(kLedger) - 1u));
    CHECK(yudi_ges_digest(kLedger, sizeof(kLedger) - 1u) !=
          yudi_ges_digest(kTopology, sizeof(kTopology) - 1u));
    CHECK(yudi_ges_collector_init(NULL) == YUDI_GES_ERR_INPUT);
}

/* Step 4: each of the 10 collector roles missing its producer must fail
 * closed with ERR_INPUT and leave outputs untouched (no zero/fake fill). */
static void test_step4_missing_collector_producers_fail_closed(void)
{
    for (unsigned role = 0; role < 10; ++role) {
        Fake f;
        YudiGmuEvidenceCollector c;
        YudiGmuEvidenceBinding b;
        YudiGmuEvidenceSources s;
        YudiGmuReleaseEvidence ev;

        good(&f);
        fresh(&c);
        s = sources(&f);
        switch (role) {
        case 0: s.boot_session = NULL; break;
        case 1: s.read_sequence = NULL; break;
        case 2: s.ledger_snapshot = NULL; break;
        case 3: s.topology_snapshot = NULL; break;
        case 4: s.lease_snapshot = NULL; break;
        case 5: s.commit_report = NULL; break;
        case 6: s.writer_registry = NULL; break;
        case 7: s.direct_read = NULL; break;
        case 8: s.firmware_report = NULL; break;
        default: s.memory_session = NULL; break;
        }
        if (role < 5) {
            memset(&b, 0xA5, sizeof(b));
            CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_ERR_INPUT);
            CHECK(c.poisoned == 0);
            CHECK(b.state == 0xA5A5A5A5u);
            CHECK(c.binds == 0);
        } else {
            CHECK(yudi_ges_bind(&c, &s, &b) == YUDI_GES_OK);
            memcpy(f.memory.boot_session, f.uuid, YUDI_GES_SESSION_BYTES);
            f.memory.owned = 1;
            memset(&ev, 0xA5, sizeof(ev));
            CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_ERR_INPUT);
            CHECK(c.poisoned == 0);
            CHECK(ev.struct_version == 0xA5A5A5A5u);
            CHECK(c.collects == 0);
        }
    }
}

/* Step 4: zero-valued producers must degrade to UNKNOWN/NOT_RUN, never
 * VERIFIED/COMPLETE. */
static void test_step4_zero_producers_never_verified(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceSources s;
    YudiGmuReleaseEvidence ev;

    /* Never-run commit report: NOT_RUN, not COMPLETE. */
    bound(&f, &c, &b);
    s = sources(&f);
    memset(&f.commit, 0, sizeof(f.commit));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.transport_state == YUDI_GMU_TRANSPORT_NOT_RUN);
    CHECK(ev.cleanup_state == YUDI_GMU_CLEANUP_NOT_RUN);
    CHECK(ev.ddr_state == YUDI_GMU_DDR_STATE_NOT_RUN);
    CHECK(ev.transport_state != YUDI_GMU_TRANSPORT_COMPLETE);
    CHECK(ev.ddr_state != YUDI_GMU_DDR_STATE_COMPLETE);
    CHECK(ev.generation_before == ev.software_ledger_generation);
    CHECK(ev.generation_after == ev.software_ledger_generation);

    /* Zero writer census: UNKNOWN, not VERIFIED. */
    bound(&f, &c, &b);
    s = sources(&f);
    memset(&f.writers, 0, sizeof(f.writers));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.writer_registry_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    /* Zero firmware report: UNKNOWN. */
    bound(&f, &c, &b);
    s = sources(&f);
    memset(&f.firmware, 0, sizeof(f.firmware));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.firmware_prealloc_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    /* Zero memory session token: UNKNOWN. */
    bound(&f, &c, &b);
    s = sources(&f);
    memset(&f.memory, 0, sizeof(f.memory));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.memory_session_state == YUDI_GMU_EVIDENCE_UNKNOWN);

    /* Zero direct readbacks for every kind: all UNKNOWN. */
    bound(&f, &c, &b);
    s = sources(&f);
    memset(f.direct, 0, sizeof(f.direct));
    CHECK(yudi_ges_collect(&c, &s, &b, &ev) == YUDI_GES_OK);
    CHECK(ev.pdc_aop_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(ev.gbif_halt_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(ev.clock_reset_state == YUDI_GMU_EVIDENCE_UNKNOWN);
    CHECK(ev.smmu_state == YUDI_GMU_EVIDENCE_UNKNOWN);
}

/* Step 4: duplicate/extra role bits in a binding are rejected rather than
 * accepted as an equivalent role mask. */
static void test_step4_duplicate_extra_role_mask_rejected(void)
{
    Fake f;
    YudiGmuEvidenceCollector c;
    YudiGmuEvidenceBinding b;
    YudiGmuEvidenceBinding bad;
    YudiGmuEvidenceSources s;

    bound(&f, &c, &b);
    s = sources(&f);
    bad = b;
    bad.source_mask = YUDI_GES_SRC_BINDING | YUDI_GES_SRC_COMMIT;
    CHECK(yudi_ges_verify(&c, &s, &bad) == YUDI_GES_ERR_INPUT);
    bad = b;
    bad.source_mask = YUDI_GES_SRC_ALL;
    CHECK(yudi_ges_verify(&c, &s, &bad) == YUDI_GES_ERR_INPUT);
    CHECK(c.poisoned == 0);
    CHECK(yudi_ges_verify(&c, &s, &b) == YUDI_GES_OK);
}

int main(void)
{
    test_bind_derives_every_expected_field();
    test_caller_supplied_expected_is_rejected();
    test_hardcoded_digest_is_rejected();
    test_all_zero_values_are_not_wildcards();
    test_read_sequence_must_be_monotonic();
    test_states_are_never_declared_by_the_caller();
    test_tcs_complete_is_not_ddr_complete();
    test_generation_and_lease_churn_fail_closed();
    test_memory_session_binds_platform_boot_token();
    test_direct_read_sequence_must_exceed_binding();
    test_direct_sequence_beyond_32_bits();
    test_same_generation_uuid_swap_is_rejected();
    test_boot_generation_churn();
    test_collect_second_read_detects_ledger_churn();
    test_commit_count_inconsistency();
    test_lease_tcs_migration();
    test_empty_writer_census_is_not_verified();
    test_poison_cannot_be_bypassed();
    test_binding_abi_and_digest();
    test_step4_missing_collector_producers_fail_closed();
    test_step4_zero_producers_never_verified();
    test_step4_duplicate_extra_role_mask_rejected();
    puts("PASS: yudi GMU stage31 evidence source binding "
         "(derived expected, monotonic sequence, digest, wildcard, poison)");
    return 0;
}
