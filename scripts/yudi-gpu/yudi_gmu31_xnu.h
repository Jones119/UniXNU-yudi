/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Pure C gmu31 stage31 XNU adapter/decision core.
 *
 * Host-testable and freestanding: no IOKit, no MMIO, no libc calls and no
 * call to the real yudi_gmu_start_stage31().  The XNU glue layer injects the
 * platform source callbacks, yudi_gmu_release_evidence_check() and the real
 * stage31 start hook; host tests inject the same production decision core
 * with counting fakes. */
#ifndef YUDI_GMU31_XNU_H
#define YUDI_GMU31_XNU_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu.h"
#include "yudi_gmu_evidence_source.h"
#include "yudi_gmu_log31.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    YUDI_GMU31_DECISION_DO_NOT_CALL = 0,
    YUDI_GMU31_DECISION_CALL = 1
} YudiGmu31Decision;

enum {
    YUDI_GMU31_OK = 0,
    YUDI_GMU31_ERR_INPUT = -1,
    YUDI_GMU31_ERR_COLLECTOR = -2,
    YUDI_GMU31_ERR_BLOCKED = -3,
    YUDI_GMU31_ERR_START = -4,
    YUDI_GMU31_ERR_EMIT = -5
};

/* The exact production gate used by yudi_gmu31_run().  Returns CALL only when
 * collector_rc == 0, binding_state == BOUND, check reason == 0, prepare
 * status OK, prepared, cm3_reset == 1, hfi_init == 0 and neither poison flag
 * is set. */
YudiGmu31Decision yudi_gmu31_decide_release(
    int collector_rc, uint32_t binding_state, uint32_t release_check_reason,
    int prepare_status, unsigned prepared, uint32_t cm3_reset,
    uint32_t hfi_init, unsigned device_poisoned, unsigned collector_poisoned);

typedef struct {
    YudiGmuEvidenceSources sources; /* 10 collector role callbacks */
    /* Session independence proof.  Set nonzero only when memory_session's boot
     * token is provably independent of the bind-time boot_session snapshot.
     * Zero (safe default), or two equal non-NULL source ids, forces
     * expected_session_valid=0 -> boot_session=absent and session_match=0. */
    unsigned session_sources_independent;
    const void *boot_session_source;
    const void *memory_session_source;
    /* Release context. */
    int prepare_status;
    unsigned prepared;
    uint32_t cm3_reset;
    uint32_t hfi_init;
    unsigned device_poisoned;
    /* XNU glue binds yudi_gmu_release_evidence_check(); host tests may inject a
     * deterministic check.  NULL fails closed with BLOCK_ABI. */
    uint32_t (*release_check)(const YudiGmuReleaseExpected *,
                              const YudiGmuReleaseEvidence *, YudiGmuStatus *);
    /* Injected stage31 start hook.  XNU glue binds the real
     * yudi_gmu_start_stage31(); host tests inject a counting fake. */
    int (*start_stage31)(void *cookie, const YudiGmuReleaseExpected *,
                         const YudiGmuReleaseEvidence *, unsigned poll_count,
                         YudiGmuResult *out);
    void *start_cookie;
    unsigned poll_count;
} YudiGmu31Platform;

typedef struct {
    /* Kept first and never cleared by the adapter, so a poisoned collector
     * cannot be re-initialised into a fresh observation by re-running. */
    YudiGmuEvidenceCollector collector;
    YudiGmuEvidenceSources original_sources;
    YudiGmuEvidenceSources wrapped_sources;
    YudiGmuEvidenceBinding binding;
    YudiGmuReleaseEvidence evidence;
    YudiGesCommit commit;
    YudiGmuResult result;
    YudiGmuLog31Record record;
    uint8_t expected_session[YUDI_GES_SESSION_BYTES];
    uint8_t memory_session[YUDI_GES_SESSION_BYTES];
    uint64_t expected_session_generation;
    unsigned expected_session_captured;
    unsigned memory_session_called;
    unsigned memory_session_captured;
    uint32_t memory_owned;
    unsigned boot_session_calls;
    unsigned memory_session_calls;
    int collector_rc;
    uint32_t release_check_reason;
    YudiGmuStatus recommended_status;
    YudiGmu31Decision decision;
    int release_status;
    unsigned start_stage31_calls;
    int emit_rc;
    size_t log_len;
} YudiGmu31Run;

/* Runs the adapter pipeline.  The caller must zero-initialise *run before the
 * first use; the adapter never clears a poisoned collector.  Returns
 * YUDI_GMU31_OK only when the collector succeeded, the decision was CALL, the
 * injected start hook returned OK and the gmu31 record emitted. */
int yudi_gmu31_run(const YudiGmu31Platform *platform, YudiGmu31Run *run,
                   char *log_buffer, size_t log_capacity);

#ifdef __cplusplus
}
#endif
#endif
