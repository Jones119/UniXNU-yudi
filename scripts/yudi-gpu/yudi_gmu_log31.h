/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Structured stage31/stage32 "gmu31" record, schema gmu31-v1.
 *
 * docs/gpu-rsc-lock-generation-audit.md §13A.4 proposes the line set and says
 * the numeric encoding must be fixed when the printer is implemented; this
 * header is that fixation:
 *
 *   - decimal: state enums, sequence numbers, generations, topology, poll and
 *     block counts, rc values (negative rc keeps its sign).
 *   - hex, zero padded: reason=%08x, cm3_reset/fw_init/hfi_ctrl_init=%08x,
 *     hfi status=%08x, digests=%016llx.
 *   - session/boot_session: canonical lowercase 8-4-4-4-12 UUID from the
 *     16 platform boot-session bytes.
 *
 * The stage31 record never claims HFI progress: mode STAGE31 refuses to print
 * at all when hfi_ready/hfi status/stage indicate HFI INIT, and always emits
 * `gmu31 hfi_init state=not_attempted`.  A blocked release with reason 0, or
 * an OK rc on a blocked release, is likewise refused instead of printed, so a
 * contradictory record cannot be mistaken for acceptance evidence.
 *
 * Emission is deterministic and all-or-nothing: on any error or a short
 * buffer the destination is zeroed and out_len is 0, so a truncated line set
 * is never parsed as a complete record.  Freestanding: no stdio.
 */
#ifndef YUDI_GMU_LOG31_H
#define YUDI_GMU_LOG31_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu.h"
#include "yudi_gmu_evidence_source.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_LOG31_SCHEMA "gmu31-v1"

/* 2048 bytes holds the full stage31 block even with every 64-bit field at
 * UINT64_MAX (measured 1309 bytes for that worst case) plus the optional
 * poison_detail line. */
enum {
    YUDI_LOG31_MIN_BYTES = 2048,
    YUDI_LOG31_MODE_STAGE31 = 1,
    YUDI_LOG31_MODE_STAGE32 = 2,
    YUDI_LOG31_OK = 0,
    YUDI_LOG31_ERR_INPUT = -1,
    YUDI_LOG31_ERR_SPACE = -2,
    YUDI_LOG31_ERR_STAGE = -3,
    YUDI_LOG31_ERR_STATE = -4
};

typedef struct {
    unsigned mode;
    uint8_t session[YUDI_GES_SESSION_BYTES];
    unsigned session_valid;
    /* Independent expectation of the boot session: the bytes recorded at bind
     * time.  It must come from a different source than session, otherwise
     * `session_match` and the boot_session field would only compare the record
     * with itself.  When absent the printer emits boot_session=absent and
     * session_match=0. */
    uint8_t expected_session[YUDI_GES_SESSION_BYTES];
    unsigned expected_session_valid;
    /* Optional: printed only when present, never synthesized. */
    const YudiGmuEvidenceBinding *binding;
    const YudiGmuReleaseExpected *expected;
    const YudiGmuReleaseEvidence *evidence;
    const YudiGesCommit *commit;
    unsigned preflight_valid;
    uint32_t cm3_reset;
    uint32_t hfi_ctrl_init;
    /* Release outcome; the fw_init result/polls come from here. */
    const YudiGmuResult *result;
    int status; /* YudiGmuStatus returned by the stage entry point */
    unsigned poisoned;
    unsigned fw_ready;
    unsigned hfi_ready;
    uint32_t hfi_status;
    unsigned hfi_status_valid;
    /* Optional poison-domain detail.  The extra line is emitted only when
     * poison_detail_valid is set, so existing records keep the same line set. */
    unsigned poison_detail_valid;
    unsigned device_poisoned;
    unsigned collector_poisoned;
    int collector_poison_reason;
    uint32_t tcs_index;
} YudiGmuLog31Record;

/* Emits the complete block into buffer.  Returns YUDI_LOG31_OK and the byte
 * length, or an error with buffer zeroed and *out_len == 0. */
int yudi_gmu_log31_emit(const YudiGmuLog31Record *record, char *buffer,
                        size_t capacity, size_t *out_len);

/* Canonical 8-4-4-4-12 lowercase UUID plus NUL.  out must hold 37 bytes. */
int yudi_gmu_log31_uuid(const uint8_t session[YUDI_GES_SESSION_BYTES],
                        char out[37]);

#ifdef __cplusplus
}
#endif
#endif
