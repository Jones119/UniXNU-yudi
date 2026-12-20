/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 read-only owner observation core (host-testable, freestanding).
 *
 * Stage31 now resolves all five ADT nodes and all five property classes, so the
 * remaining blocker is the six owner ready bits. Before any owner gets a
 * provider, this module answers a narrower question: of the facts a read-only
 * access can produce today, which owner predicate can be decided at all?
 *
 * Input is a set of already-observed read-only facts, one per owner. The caller
 * never passes a ready bit, a prepared value or a bit mask: it passes the raw
 * decode plus the platform-declared expectation, and this module classifies
 * each owner as
 *
 *   UNKNOWN     - no usable fact: not attempted, refused, mismatched or an
 *                 owner whose predicate needs a write (see below);
 *   OBSERVED    - one read-only fact was read and matched its expectation;
 *   UNAVAILABLE - the read itself failed or produced a value that cannot come
 *                 from a live block, so absence is a fact about the read, not
 *                 about the hardware.
 *
 * Invariants (host-tested):
 *   - OBSERVED is not readiness. This module owns no ready mask, calls no owner
 *     registry, has no reset seam and cannot express "prepared". The stage5
 *     validator still requires all six bits from yudi_gmu31_ready.h, so the
 *     archive stays fail-closed no matter what this module observes.
 *   - Only CLOCK has a read-only-decodable owner predicate today (the GPUCC
 *     RCG divider/source decode). Every other owner's predicate contains a
 *     write or a transport that does not exist in production, so a matching
 *     fact for them is still reported UNKNOWN with READ_ONLY_CANNOT_CLOSE.
 *   - The evaluation is a pure function of its argument: no globals, no I/O,
 *     no delay, no function pointer and therefore no write callback at all.
 *     Evaluating the same observation twice yields byte-identical output.
 *   - A zero expectation or a zero mask is a caller bug, not a wildcard match;
 *     a zero observed rate is IMPLAUSIBLE rather than "0 Hz is fast enough".
 *
 * The weak provider seam below is the only place a future platform glue could
 * supply facts. Its production default returns NOT_RUN and fills nothing; it is
 * not called from any production path and adds no boot argument.
 */
#ifndef YUDI_GMU31_OWNER_PROBE_H
#define YUDI_GMU31_OWNER_PROBE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_OWNER_PROBE_VERSION 1u

/* Owner order is the dependency order the record uses; it is deliberately not
 * the numeric order of the YUDI_GMU31_READY_* bits. Use
 * yudi_gmu31_owner_ready_bit() to name the bit an owner would report. */
enum {
    YUDI_GMU31_OWNER_CLOCK = 0,
    YUDI_GMU31_OWNER_POWER = 1,
    YUDI_GMU31_OWNER_RPMH = 2,
    YUDI_GMU31_OWNER_ICC = 3,
    YUDI_GMU31_OWNER_SMMU = 4,
    YUDI_GMU31_OWNER_GMU_PREPARE = 5,
    YUDI_GMU31_OWNER_COUNT = 6,
    YUDI_GMU31_OWNER_ALL = (1u << YUDI_GMU31_OWNER_COUNT) - 1u
};

enum {
    YUDI_GMU31_OWNER_STATE_UNKNOWN = 0,
    YUDI_GMU31_OWNER_STATE_OBSERVED = 1,
    YUDI_GMU31_OWNER_STATE_UNAVAILABLE = 2
};

/* Fact kinds. A kind names the decode, so a caller cannot label an arbitrary
 * number as "clock observed". The only read-only-decodable predicate today is
 * the GPUCC root-generator rate (source select + divider decode, compared with
 * the platform-declared target rate). */
enum {
    YUDI_GMU31_OWNER_FACT_NONE = 0,
    YUDI_GMU31_OWNER_FACT_CLOCK_RATE = 1
};

/* Fixed per-owner reasons. Every owner always carries one, including the ones
 * that are simply not observed. */
enum {
    YUDI_GMU31_OWNER_REASON_NONE = 0,
    /* Nothing was supplied for this owner in provided_mask. */
    YUDI_GMU31_OWNER_REASON_NO_FACT = 1,
    /* read_ok was 0: the read-only access itself failed. */
    YUDI_GMU31_OWNER_REASON_READ_FAILED = 2,
    /* expectation or mask was 0, which would match anything. */
    YUDI_GMU31_OWNER_REASON_WILDCARD = 3,
    /* Masked observation differs from the masked expectation. */
    YUDI_GMU31_OWNER_REASON_MISMATCH = 4,
    /* Read succeeded but the decoded value cannot come from a live block (a
     * root generator always decodes to a nonzero rate), so the read did not
     * land where it claimed. */
    YUDI_GMU31_OWNER_REASON_IMPLAUSIBLE = 5,
    /* The supplied fact kind is not the one this owner allows. */
    YUDI_GMU31_OWNER_REASON_KIND = 6,
    /* This owner's ready predicate contains a write or a missing transport, so
     * no read-only fact can decide it, however well it matches. */
    YUDI_GMU31_OWNER_REASON_READ_ONLY_CANNOT_CLOSE = 7
};

enum {
    YUDI_GMU31_OWNER_PROBE_OK = 0,
    /* NULL output, bad version/size or an owner bit outside OWNER_ALL. */
    YUDI_GMU31_OWNER_PROBE_ERR_INPUT = -1
};

/* One already-observed read-only fact.
 *   kind       which decode produced observed/expected;
 *   read_ok    1 only after the read-only access completed without error;
 *   mask       nonzero; the bits of observed/expected that are meaningful;
 *   observed   the decoded value (for CLOCK: decoded rate in Hz);
 *   expected   the platform-declared expectation (for CLOCK: target in Hz).
 * Values are never derived from each other and never guessed here. */
typedef struct {
    uint32_t kind;
    uint32_t read_ok;
    uint32_t mask;
    uint32_t observed;
    uint32_t expected;
} YudiGmu31OwnerFact;

/* Observation input. facts[] is indexed by YUDI_GMU31_OWNER_*; provided_mask
 * names the owners that were attempted at all, so "not attempted" stays
 * distinct from "attempted and failed". */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t provided_mask;
    YudiGmu31OwnerFact facts[YUDI_GMU31_OWNER_COUNT];
} YudiGmu31OwnerObservation;

/* Classified result. There is no ready mask, no prepared flag and no combined
 * "all observed" boolean: a caller can only read the per-owner state and the
 * three masks, and none of them authorises anything. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t state[YUDI_GMU31_OWNER_COUNT];
    uint32_t reason[YUDI_GMU31_OWNER_COUNT];
    uint32_t observed_mask;
    uint32_t unknown_mask;
    uint32_t unavailable_mask;
    /* Copy of the compile-time table: owners whose ready predicate a read-only
     * fact can decide. Today only YUDI_GMU31_OWNER_CLOCK. */
    uint32_t readonly_closable_mask;
} YudiGmu31OwnerProbe;

/* Classifies every owner. The result is always written (zeroed on error) so a
 * caller can log the exact state; the return value reports an input problem
 * only. This function performs no access of any kind. */
int yudi_gmu31_owner_probe_evaluate(const YudiGmu31OwnerObservation *observation,
                                    YudiGmu31OwnerProbe *out_probe);

/* The YUDI_GMU31_READY_* bit this owner would report, or 0 for an invalid
 * owner. Naming the bit is not reporting it: nothing here can set it. */
uint32_t yudi_gmu31_owner_ready_bit(uint32_t owner);

/* 1 when a read-only fact can decide this owner's ready predicate. */
unsigned yudi_gmu31_owner_readonly_closable(uint32_t owner);

const char *yudi_gmu31_owner_name(uint32_t owner);
const char *yudi_gmu31_owner_state_name(uint32_t state);
const char *yudi_gmu31_owner_reason_name(uint32_t reason);

/* Weak read-only provider seam. Production default: fills the version/size,
 * clears provided_mask, reports NOT_RUN and reads nothing. A future platform
 * provider may override it with a strong definition; nothing in this tree
 * calls it, and no boot argument enables it.
 *
 * A provider must set provided_mask for an owner only after the read-only
 * access for that owner actually completed, and must leave read_ok at 0 when
 * the access failed. It must never set a ready bit; this seam has no such
 * output. */
enum {
    YUDI_GMU31_OWNER_PROBE_READ_OK = 0,
    YUDI_GMU31_OWNER_PROBE_READ_ERR_INPUT = -1,
    /* No provider is linked, or it declined to observe this boot. */
    YUDI_GMU31_OWNER_PROBE_READ_NOT_RUN = -2,
    /* A provider ran but no owner read could be completed. */
    YUDI_GMU31_OWNER_PROBE_READ_UNAVAILABLE = -3
};

int yudi_gmu31_owner_probe_read(YudiGmu31OwnerObservation *out_observation);

#ifdef __cplusplus
}
#endif
#endif
