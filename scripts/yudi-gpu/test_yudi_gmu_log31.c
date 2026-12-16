/* Host tests for the structured gmu31-v1 record.  No hardware access. */
#include "yudi_gmu_log31.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

#define BUFFER_BYTES 2048u

static const uint8_t kSession[16] = {
    0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
};

static void complete_expected(YudiGmuReleaseExpected *expected)
{
    memset(expected, 0, sizeof(*expected));
    expected->session_id = 0x5151u;
    expected->boot_session_generation = 3;
    expected->minimum_read_sequence = 20;
    expected->software_ledger_generation = 11;
    expected->topology_revision = 0x2026u;
}

static void complete_evidence(YudiGmuReleaseEvidence *evidence)
{
    memset(evidence, 0, sizeof(*evidence));
    evidence->struct_version = YUDI_GMU_RELEASE_EVIDENCE_VERSION;
    evidence->evidence_size = sizeof(*evidence);
    evidence->session_id = 0x5151u;
    evidence->boot_session_generation = 3;
    evidence->read_sequence = 20;
    evidence->software_ledger_generation = 11;
    evidence->observed_software_generation = 11;
    evidence->topology_revision = 0x2026u;
    evidence->lease_id = 0x77u;
    evidence->writer_registry_state = YUDI_GMU_EVIDENCE_VERIFIED;
    evidence->tcs_lease_state = YUDI_GMU_EVIDENCE_LEASED;
    evidence->ddr_state = YUDI_GMU_DDR_STATE_COMPLETE;
    evidence->transport_state = YUDI_GMU_TRANSPORT_COMPLETE;
    evidence->cleanup_state = YUDI_GMU_CLEANUP_COMPLETE;
    evidence->generation_before = 11;
    evidence->generation_after = 11;
    evidence->pdc_aop_state = YUDI_GMU_EVIDENCE_VERIFIED;
    evidence->gbif_halt_state = YUDI_GMU_EVIDENCE_VERIFIED;
    evidence->clock_reset_state = YUDI_GMU_EVIDENCE_VERIFIED;
    evidence->smmu_state = YUDI_GMU_EVIDENCE_VERIFIED;
    evidence->firmware_prealloc_state = YUDI_GMU_EVIDENCE_VERIFIED;
    evidence->memory_session_state = YUDI_GMU_EVIDENCE_VERIFIED;
}

static void complete_commit(YudiGesCommit *commit)
{
    memset(commit, 0, sizeof(*commit));
    commit->submitted = 2;
    commit->completed = 2;
    commit->transport_rc = 0;
    commit->cleanup_attempted = 1;
    commit->cleanup_complete = 1;
    commit->cleanup_rc = 0;
    commit->generation_before = 11;
    commit->generation_after = 11;
}

static void complete_binding(YudiGmuEvidenceBinding *binding)
{
    memset(binding, 0, sizeof(*binding));
    binding->schema_version = YUDI_GES_SCHEMA_VERSION;
    binding->state = YUDI_GES_BINDING_BOUND;
    binding->source_mask = YUDI_GES_SRC_BINDING;
    binding->boot_digest = 0x1111222233334444ull;
    binding->ledger_digest = 0x5555666677778888ull;
    binding->topology_digest = 0x9999aaaabbbbccccull;
    binding->sequence = 20;
    binding->lease_id = 0x77;
    binding->receipt = 0xddddeeeeffff0001ull;
    complete_expected(&binding->expected);
}

static void success_record(YudiGmuLog31Record *record,
                           YudiGmuResult *result,
                           YudiGmuReleaseExpected *expected,
                           YudiGmuReleaseEvidence *evidence,
                           YudiGesCommit *commit,
                           YudiGmuEvidenceBinding *binding)
{
    memset(record, 0, sizeof(*record));
    complete_expected(expected);
    complete_evidence(evidence);
    complete_commit(commit);
    complete_binding(binding);
    memset(result, 0, sizeof(*result));
    result->stage = YUDI_GMU_STAGE_FW_INIT;
    result->fw_init_result = 0x100;
    result->polls = 1;
    result->cm3_release_attempted = 1;
    result->release_blocked = 0;
    result->release_reason = YUDI_GMU_BLOCK_NONE;

    record->mode = YUDI_LOG31_MODE_STAGE31;
    memcpy(record->session, kSession, sizeof(kSession));
    record->session_valid = 1;
    memcpy(record->expected_session, kSession, sizeof(kSession));
    record->expected_session_valid = 1;
    record->binding = binding;
    record->expected = expected;
    record->evidence = evidence;
    record->commit = commit;
    record->preflight_valid = 1;
    record->cm3_reset = 1;
    record->hfi_ctrl_init = 0;
    record->result = result;
    record->status = YUDI_GMU_OK;
    record->poisoned = 0;
    record->fw_ready = 1;
    record->hfi_ready = 0;
}

static void expect_substring(const char *buffer, const char *needle)
{
    if (!strstr(buffer, needle)) {
        fprintf(stderr, "missing line: %s\n--- record ---\n%s\n", needle,
                buffer);
        exit(1);
    }
}

static void expect_absent(const char *buffer, const char *needle)
{
    if (strstr(buffer, needle)) {
        fprintf(stderr, "unexpected text: %s\n--- record ---\n%s\n", needle,
                buffer);
        exit(1);
    }
}

static unsigned count_lines(const char *buffer)
{
    unsigned lines = 0;
    for (size_t i = 0; buffer[i]; ++i)
        if (buffer[i] == '\n') ++lines;
    return lines;
}

static void test_stage31_success_lines(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[BUFFER_BYTES];
    char line[256];
    size_t length = 0;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    CHECK(length == strlen(buffer));
    CHECK(count_lines(buffer) == 9);

    /* §13A.4 success conjunction, fixed encoding. */
    expect_substring(buffer, "gmu31 release attempted=1 blocked=0 reason=00000000\n");
    expect_substring(buffer, "gmu31 fw_init rc=0 result=00000100 polls=1 poisoned=0\n");
    expect_substring(buffer, "gmu31 hfi_init state=not_attempted\n");
    expect_substring(buffer, "gmu31 done rc=0 stage=FW_INIT poisoned=0 "
                             "fw_ready=1 hfi_ready=0\n");
    expect_substring(buffer, "gmu31 begin session=00112233-4455-6677-8899-"
                             "aabbccddeeff boot_session=00112233-4455-6677-"
                             "8899-aabbccddeeff schema=gmu31-v1 "
                             "boot_generation=3\n");
    expect_substring(buffer, "gmu31 bind boot=1111222233334444 "
                             "ledger=5555666677778888 topology=9999aaaabbbbcccc "
                             "lease=0000000000000077 receipt=ddddeeeeffff0001 "
                             "sequence=20\n");

    snprintf(line, sizeof(line),
             "gmu31 evidence session_match=1 sequence=20 min_sequence=20 "
             "ledger_generation=11 observed_generation=11 topology=8230 "
             "writer_registry=%u tcs_lease=%u lease_id=119\n",
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED,
             (unsigned)YUDI_GMU_EVIDENCE_LEASED);
    expect_substring(buffer, line);

    snprintf(line, sizeof(line),
             "gmu31 ddr_commit state=%u transport=%u cleanup=%u "
             "generation_before=11 generation_after=11 sent=2 complete=2 "
             "retained=0 transport_rc=0 cleanup_rc=0\n",
             (unsigned)YUDI_GMU_DDR_STATE_COMPLETE,
             (unsigned)YUDI_GMU_TRANSPORT_COMPLETE,
             (unsigned)YUDI_GMU_CLEANUP_COMPLETE);
    expect_substring(buffer, line);

    snprintf(line, sizeof(line),
             "gmu31 preflight pdc_aop=%u gbif_halt=%u clock_reset=%u smmu=%u "
             "firmware_prealloc=%u memory_session=%u cm3_reset=00000001 "
             "fw_init=00000100 hfi_ctrl_init=00000000\n",
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED,
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED,
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED,
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED,
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED,
             (unsigned)YUDI_GMU_EVIDENCE_VERIFIED);
    expect_substring(buffer, line);

    /* Determinism: the same record always produces the same bytes. */
    {
        char again[BUFFER_BYTES];
        size_t again_length = 0;
        CHECK(yudi_gmu_log31_emit(&record, again, sizeof(again),
                                  &again_length) == YUDI_LOG31_OK);
        CHECK(again_length == length && !strcmp(again, buffer));
    }
}

static void test_blocked_record(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[BUFFER_BYTES];
    size_t length = 0;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    result.stage = YUDI_GMU_STAGE_PREREQUISITE;
    result.fw_init_result = 0;
    result.polls = 0;
    result.cm3_release_attempted = 0;
    result.release_blocked = 1;
    result.release_reason = YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS;
    record.status = YUDI_GMU_PREREQUISITE;
    record.fw_ready = 0;
    evidence.pdc_aop_state = YUDI_GMU_EVIDENCE_STATIC_ONLY;
    evidence.gbif_halt_state = YUDI_GMU_EVIDENCE_UNKNOWN;
    evidence.clock_reset_state = YUDI_GMU_EVIDENCE_HOST_ONLY;
    evidence.smmu_state = YUDI_GMU_EVIDENCE_STALE;

    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_substring(buffer, "gmu31 release attempted=0 blocked=1 reason=00000080\n");
    expect_absent(buffer, "blocked=1 reason=00000000");
    expect_absent(buffer, "attempted=1");
    expect_substring(buffer, "gmu31 done rc=2 stage=PREREQUISITE poisoned=0 "
                             "fw_ready=0 hfi_ready=0\n");

    /* A blocked release always names its reason; reason 0 is refused. */
    result.release_reason = YUDI_GMU_BLOCK_NONE;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STATE);
    CHECK(length == 0 && buffer[0] == '\0');

    /* An OK status on a blocked release is contradictory. */
    result.release_reason = YUDI_GMU_BLOCK_SESSION;
    record.status = YUDI_GMU_OK;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STATE);

    /* Attempted and blocked at once is contradictory. */
    record.status = YUDI_GMU_IO;
    result.cm3_release_attempted = 1;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STATE);
}

static void test_stage31_never_claims_hfi(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[BUFFER_BYTES];
    size_t length = 0;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    record.hfi_ready = 1;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STAGE);
    CHECK(length == 0 && buffer[0] == '\0');

    record.hfi_ready = 0;
    record.hfi_status_valid = 1;
    record.hfi_status = 1;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STAGE);

    record.hfi_status_valid = 0;
    result.stage = YUDI_GMU_STAGE_HFI;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STAGE);
    result.stage = YUDI_GMU_STAGE_HFI_STATUS;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STAGE);

    /* stage32 is where an HFI result may be printed. */
    record.mode = YUDI_LOG31_MODE_STAGE32;
    result.stage = YUDI_GMU_STAGE_HFI;
    record.hfi_status_valid = 1;
    record.hfi_status = 1;
    record.hfi_ready = 1;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_substring(buffer, "gmu31 hfi_init rc=0 status=00000001\n");
    expect_absent(buffer, "state=not_attempted");
    expect_substring(buffer, "gmu31 done rc=0 stage=HFI poisoned=0 "
                             "fw_ready=1 hfi_ready=1\n");
}

static void test_short_buffer_is_all_or_nothing(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[YUDI_LOG31_MIN_BYTES];
    size_t length = 123;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    /* The documented minimum capacity is enough for the whole block. */
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    CHECK(length < YUDI_LOG31_MIN_BYTES);
    {
        size_t exact = 0;
        CHECK(yudi_gmu_log31_emit(&record, buffer, length + 1u, &exact) ==
              YUDI_LOG31_OK);
        CHECK(exact == length);
        /* One byte short cannot hold the NUL terminator: refuse, do not
         * emit a truncated block. */
        memset(buffer, 'x', sizeof(buffer));
        CHECK(yudi_gmu_log31_emit(&record, buffer, length, &exact) ==
              YUDI_LOG31_ERR_SPACE);
        CHECK(exact == 0);
        for (size_t i = 0; i < length; ++i) CHECK(buffer[i] == '\0');
    }

    memset(buffer, 'x', sizeof(buffer));
    CHECK(yudi_gmu_log31_emit(&record, buffer, 64, &length) ==
          YUDI_LOG31_ERR_SPACE);
    CHECK(length == 0);
    for (unsigned i = 0; i < 64; ++i) CHECK(buffer[i] == '\0');
}

static void test_input_and_abi_errors(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[BUFFER_BYTES];
    size_t length = 0;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    CHECK(yudi_gmu_log31_emit(NULL, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_INPUT);
    CHECK(yudi_gmu_log31_emit(&record, NULL, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_INPUT);
    CHECK(yudi_gmu_log31_emit(&record, buffer, 0, &length) ==
          YUDI_LOG31_ERR_INPUT);

    record.mode = 0;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_INPUT);
    record.mode = YUDI_LOG31_MODE_STAGE31;

    record.session_valid = 0;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_INPUT);
    record.session_valid = 1;

    record.result = NULL;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_INPUT);
    record.result = &result;

    evidence.evidence_size--;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_INPUT);
    evidence.evidence_size = sizeof(evidence);

    binding.state = YUDI_GES_BINDING_EMPTY;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STATE);
    binding.state = YUDI_GES_BINDING_BOUND;

    /* Optional sections stay absent instead of printing zeros. */
    record.binding = NULL;
    record.evidence = NULL;
    record.commit = NULL;
    record.preflight_valid = 0;
    record.expected = NULL;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_absent(buffer, "gmu31 bind ");
    expect_absent(buffer, "gmu31 evidence ");
    expect_absent(buffer, "gmu31 ddr_commit ");
    expect_absent(buffer, "gmu31 preflight ");
    expect_substring(buffer, "gmu31 release attempted=1 blocked=0 "
                             "reason=00000000\n");
    CHECK(count_lines(buffer) == 5);
}

static void test_uuid_format(void)
{
    char text[37];
    CHECK(yudi_gmu_log31_uuid(kSession, text) == YUDI_LOG31_OK);
    CHECK(!strcmp(text, "00112233-4455-6677-8899-aabbccddeeff"));
    CHECK(yudi_gmu_log31_uuid(NULL, text) == YUDI_LOG31_ERR_INPUT);
    CHECK(yudi_gmu_log31_uuid(kSession, NULL) == YUDI_LOG31_ERR_INPUT);
}

/* M1: the documented minimum capacity must hold the widest possible record. */
static void test_full_width_record_fits_documented_minimum(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[YUDI_LOG31_MIN_BYTES];
    size_t length = 0;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    expected.session_id = UINT64_MAX;
    expected.boot_session_generation = UINT64_MAX;
    expected.minimum_read_sequence = UINT64_MAX;
    expected.software_ledger_generation = UINT64_MAX;
    expected.topology_revision = UINT64_MAX;
    evidence.read_sequence = UINT64_MAX;
    evidence.software_ledger_generation = UINT64_MAX;
    evidence.observed_software_generation = UINT64_MAX;
    evidence.topology_revision = UINT64_MAX;
    evidence.lease_id = UINT64_MAX;
    evidence.generation_before = UINT64_MAX;
    evidence.generation_after = UINT64_MAX;
    binding.sequence = UINT64_MAX;
    binding.lease_id = UINT64_MAX;
    binding.boot_digest = UINT64_MAX;
    binding.ledger_digest = UINT64_MAX;
    binding.topology_digest = UINT64_MAX;
    binding.receipt = UINT64_MAX;
    commit.submitted = UINT32_MAX;
    commit.completed = UINT32_MAX;
    commit.retained = UINT32_MAX;
    commit.transport_rc = INT32_MIN;
    commit.cleanup_rc = INT32_MIN;
    commit.generation_before = UINT64_MAX;
    commit.generation_after = UINT64_MAX;
    result.polls = UINT32_MAX;
    result.fw_init_result = UINT32_MAX;
    result.release_reason = UINT32_MAX;

    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    CHECK(length < YUDI_LOG31_MIN_BYTES);
    CHECK(length > 1000);
    expect_substring(buffer, "transport_rc=-2147483648");
}

/* The expectation must be an independent boot session; when it is absent the
 * record says so instead of echoing the observation back to itself. */
static void test_session_expectation_is_independent(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[BUFFER_BYTES];
    size_t length = 0;

    /* Same bytes: match. */
    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_substring(buffer, "gmu31 evidence session_match=1");

    /* Different expected boot session: no match, and both UUIDs are printed. */
    record.expected_session[0] ^= 0xffu;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_substring(buffer, "gmu31 evidence session_match=0");
    expect_substring(buffer, "boot_session=ff112233-4455-6677-8899-"
                             "aabbccddeeff");

    /* No independent expectation: session_match=0 and boot_session=absent. */
    record.expected_session_valid = 0;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_substring(buffer, "boot_session=absent");
    expect_substring(buffer, "gmu31 evidence session_match=0");
}

/* M4: a stage31 record may not carry any HFI sign, including a readback that
 * says HFI_CTRL_INIT was already set. */
static void test_stage31_rejects_hfi_ctrl_init_readback(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char buffer[BUFFER_BYTES];
    size_t length = 0;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    record.hfi_ctrl_init = 1;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_ERR_STAGE);
    CHECK(length == 0 && buffer[0] == '\0');

    /* stage32 may print it, and then the readback is visible. */
    record.mode = YUDI_LOG31_MODE_STAGE32;
    result.stage = YUDI_GMU_STAGE_HFI;
    record.hfi_status_valid = 1;
    record.hfi_status = 1;
    record.hfi_ready = 1;
    CHECK(yudi_gmu_log31_emit(&record, buffer, sizeof(buffer), &length) ==
          YUDI_LOG31_OK);
    expect_substring(buffer, "hfi_ctrl_init=00000001");
}

/* A capacity below two bytes cannot hold a record; the destination is still
 * cleared as far as it exists. */
static void test_tiny_capacity_clears_buffer(void)
{
    YudiGmuLog31Record record;
    YudiGmuResult result;
    YudiGmuReleaseExpected expected;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuEvidenceBinding binding;
    char tiny[8];
    size_t length = 99;

    success_record(&record, &result, &expected, &evidence, &commit, &binding);
    memset(tiny, 'x', sizeof(tiny));
    CHECK(yudi_gmu_log31_emit(&record, tiny, 1, &length) ==
          YUDI_LOG31_ERR_INPUT);
    CHECK(length == 0 && tiny[0] == '\0');
    CHECK(tiny[1] == 'x');

    memset(tiny, 'x', sizeof(tiny));
    CHECK(yudi_gmu_log31_emit(&record, tiny, 0, &length) ==
          YUDI_LOG31_ERR_INPUT);
    CHECK(length == 0 && tiny[0] == 'x');
}

int main(void)
{
    test_stage31_success_lines();
    test_blocked_record();
    test_stage31_never_claims_hfi();
    test_short_buffer_is_all_or_nothing();
    test_input_and_abi_errors();
    test_uuid_format();
    test_full_width_record_fits_documented_minimum();
    test_session_expectation_is_independent();
    test_stage31_rejects_hfi_ctrl_init_readback();
    test_tiny_capacity_clears_buffer();
    puts("PASS: yudi gmu31-v1 structured stage31 record "
         "(encoding, stage31/32 split, fail-closed cases)");
    return 0;
}
