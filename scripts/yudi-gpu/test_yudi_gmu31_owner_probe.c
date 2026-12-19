/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host unit tests for the GMU31 read-only owner observation core.
 *
 * Every case feeds synthetic read-only facts and checks the fixed per-owner
 * state, the fixed reason code and the three masks. The cases prove the two
 * properties the stage31 record depends on: no fact set can make an owner
 * READY (the readiness registry stays at 0 in every case), and an owner whose
 * predicate contains a write can never become OBSERVED however well its fact
 * matches.
 *
 * The registry is linked here only to assert that its mask stays 0; the probe
 * module does not reference it. No device, IOKit or MMIO access. */
#define YUDI_GMU31_READY_HOST_TEST 1

#include "yudi_gmu31_owner_probe.h"
#include "yudi_gmu31_ready.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* Clock target used by the matching cases: the measured GPLL0 out_even (300
 * MHz) divided by two, i.e. the HUB row. It is a test value, not evidence. */
#define TEST_CLOCK_TARGET_HZ 150000000u
#define TEST_CLOCK_MEASURED_HZ 150000460u

static void observation_init(YudiGmu31OwnerObservation *observation)
{
    memset(observation, 0, sizeof(*observation));
    observation->struct_version = YUDI_GMU31_OWNER_PROBE_VERSION;
    observation->struct_size = (uint32_t)sizeof(*observation);
}

static void set_fact(YudiGmu31OwnerObservation *observation, uint32_t owner,
                     uint32_t kind, uint32_t read_ok, uint32_t mask,
                     uint32_t observed, uint32_t expected)
{
    observation->provided_mask |= 1u << owner;
    observation->facts[owner].kind = kind;
    observation->facts[owner].read_ok = read_ok;
    observation->facts[owner].mask = mask;
    observation->facts[owner].observed = observed;
    observation->facts[owner].expected = expected;
}

static void set_clock(YudiGmu31OwnerObservation *observation, uint32_t read_ok,
                      uint32_t mask, uint32_t observed, uint32_t expected)
{
    set_fact(observation, YUDI_GMU31_OWNER_CLOCK,
             YUDI_GMU31_OWNER_FACT_CLOCK_RATE, read_ok, mask, observed,
             expected);
}

/* The readiness registry is the only source stage5 accepts, and nothing here
 * may move it. Asserted after every evaluation. */
static void check_no_ready(void)
{
    CHECK(yudi_gmu31_ready_mask() == 0u);
}

static void check_all_unknown(const YudiGmu31OwnerProbe *probe)
{
    CHECK(probe->observed_mask == 0u);
    CHECK(probe->unknown_mask == YUDI_GMU31_OWNER_ALL);
    CHECK(probe->unavailable_mask == 0u);
    for (uint32_t owner = 0; owner < YUDI_GMU31_OWNER_COUNT; ++owner) {
        CHECK(probe->state[owner] == YUDI_GMU31_OWNER_STATE_UNKNOWN);
        CHECK(probe->reason[owner] == YUDI_GMU31_OWNER_REASON_NO_FACT);
    }
}

static void case_all_unknown(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    observation_init(&observation);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    check_all_unknown(&probe);
    check_no_ready();

    /* The closable mask is a compile-time table copy, not a runtime claim. */
    CHECK(probe.readonly_closable_mask == (1u << YUDI_GMU31_OWNER_CLOCK));
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_CLOCK) == 1u);
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_POWER) == 0u);
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_RPMH) == 0u);
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_ICC) == 0u);
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_SMMU) == 0u);
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_GMU_PREPARE) ==
          0u);

    /* Owner naming maps to the ready bits by name, not by numeric order. */
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_CLOCK) ==
          YUDI_GMU31_READY_CLOCK);
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_POWER) ==
          YUDI_GMU31_READY_POWER);
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_RPMH) ==
          YUDI_GMU31_READY_RPMH);
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_ICC) ==
          YUDI_GMU31_READY_ICC_RELEASE);
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_SMMU) ==
          YUDI_GMU31_READY_SMMU);
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_GMU_PREPARE) ==
          YUDI_GMU31_READY_GMU_PREPARE);
    CHECK(yudi_gmu31_owner_ready_bit(YUDI_GMU31_OWNER_COUNT) == 0u);
    CHECK(yudi_gmu31_owner_readonly_closable(YUDI_GMU31_OWNER_COUNT) == 0u);
}

static void case_input_validation(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    observation_init(&observation);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, NULL) ==
          YUDI_GMU31_OWNER_PROBE_ERR_INPUT);
    CHECK(yudi_gmu31_owner_probe_evaluate(NULL, &probe) ==
          YUDI_GMU31_OWNER_PROBE_ERR_INPUT);
    check_all_unknown(&probe);
    check_no_ready();

    observation_init(&observation);
    observation.struct_version = YUDI_GMU31_OWNER_PROBE_VERSION + 1u;
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_ERR_INPUT);
    check_all_unknown(&probe);

    observation_init(&observation);
    observation.struct_size = (uint32_t)sizeof(observation) - 4u;
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_ERR_INPUT);
    check_all_unknown(&probe);

    /* An owner bit outside the six is a caller bug, not an extra owner. */
    observation_init(&observation);
    observation.provided_mask = YUDI_GMU31_OWNER_ALL | 0x40u;
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_ERR_INPUT);
    check_all_unknown(&probe);
    check_no_ready();
}

static void case_clock_read_failed(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    observation_init(&observation);
    set_clock(&observation, 0u, 0xffffffffu, TEST_CLOCK_MEASURED_HZ,
              TEST_CLOCK_TARGET_HZ);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_UNAVAILABLE);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_READ_FAILED);
    CHECK(probe.observed_mask == 0u);
    CHECK(probe.unavailable_mask == (1u << YUDI_GMU31_OWNER_CLOCK));
    /* A failed read must not touch any other owner's default. */
    CHECK(probe.state[YUDI_GMU31_OWNER_POWER] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(probe.reason[YUDI_GMU31_OWNER_POWER] ==
          YUDI_GMU31_OWNER_REASON_NO_FACT);
    check_no_ready();
}

static void case_clock_wildcards(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    /* Zero expectation: refused instead of matching anything. */
    observation_init(&observation);
    set_clock(&observation, 1u, 0xffffffffu, TEST_CLOCK_MEASURED_HZ, 0u);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_WILDCARD);
    CHECK(probe.observed_mask == 0u);

    /* Zero mask: same refusal. */
    observation_init(&observation);
    set_clock(&observation, 1u, 0u, TEST_CLOCK_MEASURED_HZ,
              TEST_CLOCK_TARGET_HZ);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_WILDCARD);
    CHECK(probe.observed_mask == 0u);
    check_no_ready();
}

static void case_clock_zero_rate(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    /* A live root generator never decodes to 0 Hz: the read missed the block. */
    observation_init(&observation);
    set_clock(&observation, 1u, 0xffffffffu, 0u, TEST_CLOCK_TARGET_HZ);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_UNAVAILABLE);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_IMPLAUSIBLE);
    CHECK(probe.observed_mask == 0u);
    check_no_ready();
}

static void case_clock_mismatch(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    /* The parked CXO row measured on hardware: a real read, wrong frequency. */
    observation_init(&observation);
    set_clock(&observation, 1u, 0xffffffffu, 19200144u, TEST_CLOCK_TARGET_HZ);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_MISMATCH);
    CHECK(probe.observed_mask == 0u);
    check_no_ready();
}

static void case_clock_wrong_kind(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    observation_init(&observation);
    set_fact(&observation, YUDI_GMU31_OWNER_CLOCK, YUDI_GMU31_OWNER_FACT_NONE,
             1u, 0xffffffffu, TEST_CLOCK_TARGET_HZ, TEST_CLOCK_TARGET_HZ);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_KIND);
    CHECK(probe.observed_mask == 0u);
    check_no_ready();
}

static void case_clock_observed(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    observation_init(&observation);
    set_clock(&observation, 1u, 0xffffffffu, TEST_CLOCK_TARGET_HZ,
              TEST_CLOCK_TARGET_HZ);
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(probe.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_OBSERVED);
    CHECK(probe.reason[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_REASON_NONE);
    CHECK(probe.observed_mask == (1u << YUDI_GMU31_OWNER_CLOCK));
    CHECK(probe.unknown_mask ==
          (YUDI_GMU31_OWNER_ALL & ~(1u << YUDI_GMU31_OWNER_CLOCK)));
    CHECK(probe.unavailable_mask == 0u);
    /* The one case that observes something still observes no readiness. */
    check_no_ready();
}

static void case_non_closable_owner_refused(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    /* POWER, RPMH, ICC, SMMU and GMU_PREPARE each get a perfectly matching
     * fact. None of them may become OBSERVED: their predicates contain a vote,
     * a commit, a context program or a CM3 release. */
    for (uint32_t owner = YUDI_GMU31_OWNER_POWER;
         owner < YUDI_GMU31_OWNER_COUNT; ++owner) {
        observation_init(&observation);
        set_fact(&observation, owner, YUDI_GMU31_OWNER_FACT_CLOCK_RATE, 1u,
                 0xffffffffu, TEST_CLOCK_TARGET_HZ, TEST_CLOCK_TARGET_HZ);
        CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
              YUDI_GMU31_OWNER_PROBE_OK);
        CHECK(probe.state[owner] == YUDI_GMU31_OWNER_STATE_UNKNOWN);
        CHECK(probe.reason[owner] ==
              YUDI_GMU31_OWNER_REASON_READ_ONLY_CANNOT_CLOSE);
        CHECK(probe.observed_mask == 0u);
        CHECK(probe.unknown_mask == YUDI_GMU31_OWNER_ALL);
    }
    check_no_ready();
}

static void case_mixed_and_idempotent(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe first;
    YudiGmu31OwnerProbe second;

    observation_init(&observation);
    set_clock(&observation, 1u, 0xffffffffu, TEST_CLOCK_TARGET_HZ,
              TEST_CLOCK_TARGET_HZ);
    set_fact(&observation, YUDI_GMU31_OWNER_POWER,
             YUDI_GMU31_OWNER_FACT_CLOCK_RATE, 1u, 0xffffffffu,
             TEST_CLOCK_TARGET_HZ, TEST_CLOCK_TARGET_HZ);
    set_fact(&observation, YUDI_GMU31_OWNER_SMMU,
             YUDI_GMU31_OWNER_FACT_CLOCK_RATE, 0u, 0xffffffffu, 0u,
             TEST_CLOCK_TARGET_HZ);

    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &first) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(first.state[YUDI_GMU31_OWNER_CLOCK] ==
          YUDI_GMU31_OWNER_STATE_OBSERVED);
    CHECK(first.state[YUDI_GMU31_OWNER_POWER] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(first.state[YUDI_GMU31_OWNER_SMMU] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(first.reason[YUDI_GMU31_OWNER_SMMU] ==
          YUDI_GMU31_OWNER_REASON_READ_ONLY_CANNOT_CLOSE);
    CHECK(first.state[YUDI_GMU31_OWNER_RPMH] ==
          YUDI_GMU31_OWNER_STATE_UNKNOWN);
    CHECK(first.observed_mask == (1u << YUDI_GMU31_OWNER_CLOCK));
    check_no_ready();

    /* Repeated observation of the same facts is idempotent byte for byte. */
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &second) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    CHECK(memcmp(&first, &second, sizeof(first)) == 0);
    check_no_ready();
}

static void case_seam_default(void)
{
    YudiGmu31OwnerObservation observation;
    YudiGmu31OwnerProbe probe;

    memset(&observation, 0xff, sizeof(observation));
    CHECK(yudi_gmu31_owner_probe_read(&observation) ==
          YUDI_GMU31_OWNER_PROBE_READ_NOT_RUN);
    CHECK(observation.struct_version == YUDI_GMU31_OWNER_PROBE_VERSION);
    CHECK(observation.struct_size == (uint32_t)sizeof(observation));
    CHECK(observation.provided_mask == 0u);
    /* The default seam must not leave a poisoned-looking fact behind. */
    for (uint32_t owner = 0; owner < YUDI_GMU31_OWNER_COUNT; ++owner) {
        CHECK(observation.facts[owner].kind == YUDI_GMU31_OWNER_FACT_NONE);
        CHECK(observation.facts[owner].read_ok == 0u);
        CHECK(observation.facts[owner].observed == 0u);
        CHECK(observation.facts[owner].expected == 0u);
    }
    CHECK(yudi_gmu31_owner_probe_evaluate(&observation, &probe) ==
          YUDI_GMU31_OWNER_PROBE_OK);
    check_all_unknown(&probe);
    check_no_ready();

    CHECK(yudi_gmu31_owner_probe_read(NULL) ==
          YUDI_GMU31_OWNER_PROBE_READ_ERR_INPUT);
}

static void case_names(void)
{
    CHECK(strcmp(yudi_gmu31_owner_name(YUDI_GMU31_OWNER_CLOCK), "clock") == 0);
    CHECK(strcmp(yudi_gmu31_owner_name(YUDI_GMU31_OWNER_GMU_PREPARE),
                 "gmu-prepare") == 0);
    CHECK(strcmp(yudi_gmu31_owner_name(YUDI_GMU31_OWNER_COUNT), "unknown") ==
          0);
    CHECK(strcmp(yudi_gmu31_owner_state_name(YUDI_GMU31_OWNER_STATE_OBSERVED),
                 "observed") == 0);
    CHECK(strcmp(yudi_gmu31_owner_state_name(99u), "unknown") == 0);
    CHECK(strcmp(yudi_gmu31_owner_reason_name(
                     YUDI_GMU31_OWNER_REASON_READ_ONLY_CANNOT_CLOSE),
                 "read-only-cannot-close") == 0);
    CHECK(strcmp(yudi_gmu31_owner_reason_name(99u), "unknown") == 0);
    check_no_ready();
}

int main(void)
{
    case_all_unknown();
    case_input_validation();
    case_clock_read_failed();
    case_clock_wildcards();
    case_clock_zero_rate();
    case_clock_mismatch();
    case_clock_wrong_kind();
    case_clock_observed();
    case_non_closable_owner_refused();
    case_mixed_and_idempotent();
    case_seam_default();
    case_names();
    printf("yudi_gmu31_owner_probe: 12 cases PASS\n");
    return 0;
}
