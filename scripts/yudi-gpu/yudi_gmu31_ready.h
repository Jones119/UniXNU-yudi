/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Owner readiness registry for the GMU31 stage5 platform preparation.
 *
 * Each owning subsystem (ICC release authority, RPMh, clock, power, SMMU, GMU
 * prepare) is the only party allowed to report its own bit. Nothing in this
 * module derives a bit: the mask starts at 0, and the only production reporter
 * is the CLOCK producer (yudi_gmu31_clock_ready_xnu.cpp), which reports 1<<2
 * and only after its read-only conditions were all proven. The other five
 * owners report nothing, so stage5 stays fail-closed.
 *
 * Reporting is one bit per call, idempotent for an already-set bit and
 * rejected (without changing the mask) for zero, unknown or multi-bit
 * requests. There is no un-report path in a production build: readiness must
 * not be withdrawn silently at runtime. The reset helper exists only when
 * YUDI_GMU31_READY_HOST_TEST is defined, so the host tests can isolate cases.
 */
#ifndef YUDI_GMU31_READY_H
#define YUDI_GMU31_READY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Values deliberately mirror YUDI_GMU31_PLATFORM_READY_*; stage5 passes the
 * mask through to the v1 validator, so a divergence would be a bug. */
enum {
    YUDI_GMU31_READY_ICC_RELEASE = 1u << 0,
    YUDI_GMU31_READY_RPMH = 1u << 1,
    YUDI_GMU31_READY_CLOCK = 1u << 2,
    YUDI_GMU31_READY_POWER = 1u << 3,
    YUDI_GMU31_READY_SMMU = 1u << 4,
    YUDI_GMU31_READY_GMU_PREPARE = 1u << 5,
    YUDI_GMU31_READY_ALL = (1u << 6) - 1u
};

enum {
    YUDI_GMU31_READY_OK = 0,
    /* NULL-free API: zero bits is a caller bug, not a readiness fact. */
    YUDI_GMU31_READY_ERR_ARGUMENT = -1,
    /* A bit outside YUDI_GMU31_READY_ALL is rejected, not masked off. */
    YUDI_GMU31_READY_ERR_UNKNOWN_BIT = -2,
    /* Exactly one bit per report; a combined report cannot be attributed. */
    YUDI_GMU31_READY_ERR_MULTI_BIT = -3
};

/* Reports one owner ready bit. Returns OK, including for a repeated report of
 * an already-set bit. On any error the mask is left untouched. */
int yudi_gmu31_ready_report(uint32_t bits);

/* Current mask. 0 means no owner has reported; it is never implied. */
uint32_t yudi_gmu31_ready_mask(void);

/* Bits that must all be reported before stage5 may report prepared. */
uint32_t yudi_gmu31_ready_required(void);

const char *yudi_gmu31_ready_error_name(int error);

#ifdef YUDI_GMU31_READY_HOST_TEST
/* Host-test-only seam: clears the registry between cases. Not compiled into a
 * production object and therefore never exported or linked accidentally. */
void yudi_gmu31_ready_reset(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
