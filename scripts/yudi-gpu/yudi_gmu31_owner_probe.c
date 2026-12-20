/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 read-only owner observation core. Freestanding: no libc, no IOKit, no
 * MMIO, no atomics and no writable global state. The evaluation is a pure
 * function of the supplied facts, so a repeated call cannot accumulate
 * anything and there is no un-observe path to get wrong. */
#include "yudi_gmu31_owner_probe.h"

#include "yudi_gmu31_ready.h"

#if defined(__GNUC__) || defined(__clang__)
#define YUDI_OWNER_PROBE_WEAK __attribute__((weak))
#else
#define YUDI_OWNER_PROBE_WEAK
#endif

/* Per-owner predicate shape. allowed_kind NONE means no read-only decode can
 * decide the predicate: the owner's readiness contains a write (vote, commit,
 * context programming, CM3 release) or a transport that production does not
 * have, so a matching fact for it is still not an observation of readiness. */
typedef struct {
    uint32_t allowed_kind;
    uint32_t ready_bit;
    unsigned readonly_closable;
} OwnerRule;

static const OwnerRule kOwnerRules[YUDI_GMU31_OWNER_COUNT] = {
    { YUDI_GMU31_OWNER_FACT_CLOCK_RATE, YUDI_GMU31_READY_CLOCK, 1u },
    { YUDI_GMU31_OWNER_FACT_NONE, YUDI_GMU31_READY_POWER, 0u },
    { YUDI_GMU31_OWNER_FACT_NONE, YUDI_GMU31_READY_RPMH, 0u },
    { YUDI_GMU31_OWNER_FACT_NONE, YUDI_GMU31_READY_ICC_RELEASE, 0u },
    { YUDI_GMU31_OWNER_FACT_NONE, YUDI_GMU31_READY_SMMU, 0u },
    { YUDI_GMU31_OWNER_FACT_NONE, YUDI_GMU31_READY_GMU_PREPARE, 0u },
};

static const char *const kOwnerNames[YUDI_GMU31_OWNER_COUNT] = {
    "clock", "power", "rpmh", "icc", "smmu", "gmu-prepare",
};

static void probe_zero(void *destination, uint32_t bytes)
{
    uint8_t *p = (uint8_t *)destination;

    for (uint32_t i = 0; i < bytes; ++i) p[i] = 0u;
}

static void probe_copy(void *destination, const void *source, uint32_t bytes)
{
    uint8_t *d = (uint8_t *)destination;
    const uint8_t *s = (const uint8_t *)source;

    for (uint32_t i = 0; i < bytes; ++i) d[i] = s[i];
}

/* Writes the empty result: every owner UNKNOWN/NO_FACT and all masks zero. */
static void probe_init(YudiGmu31OwnerProbe *probe)
{
    probe_zero(probe, (uint32_t)sizeof(*probe));
    probe->struct_version = YUDI_GMU31_OWNER_PROBE_VERSION;
    probe->struct_size = (uint32_t)sizeof(*probe);
    for (uint32_t owner = 0; owner < YUDI_GMU31_OWNER_COUNT; ++owner) {
        probe->state[owner] = YUDI_GMU31_OWNER_STATE_UNKNOWN;
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_NO_FACT;
    }
    probe->unknown_mask = YUDI_GMU31_OWNER_ALL;
    for (uint32_t owner = 0; owner < YUDI_GMU31_OWNER_COUNT; ++owner) {
        if (kOwnerRules[owner].readonly_closable)
            probe->readonly_closable_mask |= 1u << owner;
    }
}

static void probe_classify(uint32_t owner, const YudiGmu31OwnerFact *fact,
                           YudiGmu31OwnerProbe *probe)
{
    const OwnerRule *rule = &kOwnerRules[owner];

    /* Unknown-safe default; every branch below narrows it explicitly. */
    probe->state[owner] = YUDI_GMU31_OWNER_STATE_UNKNOWN;
    if (rule->allowed_kind == YUDI_GMU31_OWNER_FACT_NONE) {
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_READ_ONLY_CANNOT_CLOSE;
        return;
    }
    if (fact->kind != rule->allowed_kind) {
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_KIND;
        return;
    }
    if (fact->read_ok == 0u) {
        probe->state[owner] = YUDI_GMU31_OWNER_STATE_UNAVAILABLE;
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_READ_FAILED;
        return;
    }
    /* A zero expectation or mask would match any observation, which is the
     * same wildcard the evidence binding refuses. */
    if (fact->expected == 0u || fact->mask == 0u) {
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_WILDCARD;
        return;
    }
    /* A root generator always decodes to a nonzero rate; a zero decode means
     * the read did not land in a live block (unclocked or wrong window). That
     * is an absence of observation, not a wrong frequency. */
    if (fact->observed == 0u) {
        probe->state[owner] = YUDI_GMU31_OWNER_STATE_UNAVAILABLE;
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_IMPLAUSIBLE;
        return;
    }
    if ((fact->observed & fact->mask) != (fact->expected & fact->mask)) {
        probe->reason[owner] = YUDI_GMU31_OWNER_REASON_MISMATCH;
        return;
    }
    probe->state[owner] = YUDI_GMU31_OWNER_STATE_OBSERVED;
    probe->reason[owner] = YUDI_GMU31_OWNER_REASON_NONE;
}

int yudi_gmu31_owner_probe_evaluate(const YudiGmu31OwnerObservation *observation,
                                    YudiGmu31OwnerProbe *out_probe)
{
    YudiGmu31OwnerProbe probe;

    if (!out_probe) return YUDI_GMU31_OWNER_PROBE_ERR_INPUT;
    probe_init(&probe);
    if (!observation ||
        observation->struct_version != YUDI_GMU31_OWNER_PROBE_VERSION ||
        observation->struct_size != (uint32_t)sizeof(*observation) ||
        (observation->provided_mask & ~YUDI_GMU31_OWNER_ALL) != 0u) {
        probe_copy(out_probe, &probe, (uint32_t)sizeof(probe));
        return YUDI_GMU31_OWNER_PROBE_ERR_INPUT;
    }

    probe.observed_mask = 0u;
    probe.unknown_mask = 0u;
    probe.unavailable_mask = 0u;
    for (uint32_t owner = 0; owner < YUDI_GMU31_OWNER_COUNT; ++owner) {
        const uint32_t bit = 1u << owner;

        /* An owner that was not attempted keeps the NO_FACT default: a fact
         * struct left at zero must not be read as "observed zero". */
        if ((observation->provided_mask & bit) != 0u)
            probe_classify(owner, &observation->facts[owner], &probe);
        if (probe.state[owner] == YUDI_GMU31_OWNER_STATE_OBSERVED)
            probe.observed_mask |= bit;
        else if (probe.state[owner] == YUDI_GMU31_OWNER_STATE_UNAVAILABLE)
            probe.unavailable_mask |= bit;
        else
            probe.unknown_mask |= bit;
    }
    probe_copy(out_probe, &probe, (uint32_t)sizeof(probe));
    return YUDI_GMU31_OWNER_PROBE_OK;
}

uint32_t yudi_gmu31_owner_ready_bit(uint32_t owner)
{
    if (owner >= YUDI_GMU31_OWNER_COUNT) return 0u;
    return kOwnerRules[owner].ready_bit;
}

unsigned yudi_gmu31_owner_readonly_closable(uint32_t owner)
{
    if (owner >= YUDI_GMU31_OWNER_COUNT) return 0u;
    return kOwnerRules[owner].readonly_closable;
}

const char *yudi_gmu31_owner_name(uint32_t owner)
{
    if (owner >= YUDI_GMU31_OWNER_COUNT) return "unknown";
    return kOwnerNames[owner];
}

const char *yudi_gmu31_owner_state_name(uint32_t state)
{
    switch (state) {
    case YUDI_GMU31_OWNER_STATE_UNKNOWN:
        return "unknown";
    case YUDI_GMU31_OWNER_STATE_OBSERVED:
        return "observed";
    case YUDI_GMU31_OWNER_STATE_UNAVAILABLE:
        return "unavailable";
    default:
        return "unknown";
    }
}

const char *yudi_gmu31_owner_reason_name(uint32_t reason)
{
    switch (reason) {
    case YUDI_GMU31_OWNER_REASON_NONE:
        return "none";
    case YUDI_GMU31_OWNER_REASON_NO_FACT:
        return "no-fact";
    case YUDI_GMU31_OWNER_REASON_READ_FAILED:
        return "read-failed";
    case YUDI_GMU31_OWNER_REASON_WILDCARD:
        return "wildcard";
    case YUDI_GMU31_OWNER_REASON_MISMATCH:
        return "mismatch";
    case YUDI_GMU31_OWNER_REASON_IMPLAUSIBLE:
        return "implausible";
    case YUDI_GMU31_OWNER_REASON_KIND:
        return "kind";
    case YUDI_GMU31_OWNER_REASON_READ_ONLY_CANNOT_CLOSE:
        return "read-only-cannot-close";
    default:
        return "unknown";
    }
}

/* Production default: no provider is linked, so nothing is read and no owner
 * is claimed as attempted. A strong provider overrides this definition. */
YUDI_OWNER_PROBE_WEAK int
yudi_gmu31_owner_probe_read(YudiGmu31OwnerObservation *out_observation)
{
    if (!out_observation) return YUDI_GMU31_OWNER_PROBE_READ_ERR_INPUT;
    probe_zero(out_observation, (uint32_t)sizeof(*out_observation));
    out_observation->struct_version = YUDI_GMU31_OWNER_PROBE_VERSION;
    out_observation->struct_size = (uint32_t)sizeof(*out_observation);
    out_observation->provided_mask = 0u;
    return YUDI_GMU31_OWNER_PROBE_READ_NOT_RUN;
}
