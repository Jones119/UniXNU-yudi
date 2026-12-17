/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only stage31/stage32 HFI contract checks for yudi.
 *
 * This module validates the static HFI table geometry, runtime queue indices,
 * request/ACK matching and the stage31/stage32 boundary.  It performs no
 * queue access, MMIO, polling or command submission and never calls
 * yudi_gmu_start_stage31()/yudi_gmu_start_hfi().
 *
 * Upstream reference (read-only, not copied): UniXNU-diting
 * 8451e9de61c5eb6144bcb888609bff5a5efc34d6 drivers/DitingAdreno/
 * DitingAdrenoHfi.c and DitingAdrenoGmu.c.  yudi keeps its own layout,
 * status names and fail-closed poison semantics.
 */
#ifndef YUDI_HFI_CONTRACT_H
#define YUDI_HFI_CONTRACT_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_hfi.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_HFI_CONTRACT_STAGE31 = 31,
    YUDI_HFI_CONTRACT_STAGE32 = 32
};

#define YUDI_HFI_CONTRACT_SESSION_BYTES 16u

enum {
    YUDI_HFI_CONTRACT_OK = 0,
    YUDI_HFI_CONTRACT_ERR_ARGUMENT = -1,
    YUDI_HFI_CONTRACT_ERR_LAYOUT = -2,
    YUDI_HFI_CONTRACT_ERR_BOUNDS = -3,
    YUDI_HFI_CONTRACT_ERR_STAGE = -4,
    YUDI_HFI_CONTRACT_ERR_ACK = -5,
    YUDI_HFI_CONTRACT_ERR_SEQUENCE = -6,
    YUDI_HFI_CONTRACT_ERR_DUPLICATE = -7,
    YUDI_HFI_CONTRACT_ERR_POISONED = -8,
    YUDI_HFI_CONTRACT_ERR_STATUS = -9,
    YUDI_HFI_CONTRACT_ERR_FIRMWARE = -10,
    YUDI_HFI_CONTRACT_ERR_BUSY = -11,
    /* Stage32 request header is not a CMD message (never an ACK error). */
    YUDI_HFI_CONTRACT_ERR_TYPE = -12,
    /* Missing/mismatched session binding or stage31 session-bound digest. */
    YUDI_HFI_CONTRACT_ERR_SESSION = -13
};

enum {
    /* Diting uses a 4095-sequence modulo; 4095 is not a wire sequence. */
    YUDI_HFI_CONTRACT_MAX_SEQUENCE = 4094u,
    /* gen7 ACK is either hdr/req/result or hdr/req/result/gmu_status. */
    YUDI_HFI_CONTRACT_ACK_DWORDS = 3u,
    YUDI_HFI_CONTRACT_ACK_STATUS_DWORDS = 4u,
    YUDI_HFI_CONTRACT_MAX_ACK_DWORDS = 4u
};

/* Validates the full HFI table layout against the caller-owned extent:
 * 210-dword table, three active queues, 848-byte queue0 offset, debug queue
 * priority 40 and 1024-dword queues.  Every queue span and runtime read/write
 * index must stay inside [table_iova, table_iova + extent_bytes).  This is a
 * structural check only; it does not read or write memory. */
int yudi_hfi_contract_table(const YudiHfiTable *table, uint32_t table_iova,
                            size_t extent_bytes);

/* Pure stage31 observation check: only CM3 release + FW_INIT are permitted.
 * Any HFI INIT/readiness/status/request evidence is rejected as ERR_STAGE.
 * FW_INIT error bits 0xe00 are ERR_FIRMWARE; missing completion is ERR_STATUS. */
int yudi_hfi_contract_stage31_check(unsigned cm3_release_attempted,
                                    uint32_t cm3_reset_readback,
                                    uint32_t fw_init_result,
                                    unsigned fw_init_ready,
                                    unsigned hfi_init_attempted,
                                    unsigned hfi_ready,
                                    unsigned hfi_status_valid,
                                    unsigned hfi_request_sent);

/* Host-side stage31/stage32 contract state.  Only the stage32 path may record
 * an HFI INIT and accept a matching ACK; stage31 remains release + FW_INIT. */
typedef struct {
    unsigned stage;
    unsigned poisoned;
    unsigned cm3_release_attempted;
    unsigned fw_init_ready;
    uint32_t fw_init_result;
    unsigned hfi_init_attempted;
    unsigned hfi_init_ready;
    uint32_t hfi_status;
    unsigned hfi_status_valid;
    unsigned pending;
    uint32_t pending_header;
    uint32_t pending_sequence;
    unsigned sequence_valid;
    uint32_t last_sequence;
    unsigned ack_valid;
    uint32_t last_ack_header;
    unsigned ack_count;
    uint8_t session[YUDI_HFI_CONTRACT_SESSION_BYTES];
    unsigned session_bound;
    uint64_t stage31_digest;
    unsigned stage31_digest_valid;
    /* Bitmap of every ACK sequence already consumed by this state (0..4094).
     * Remembering only the most recent header would accept an old ACK once
     * the 4095-sequence space wraps and the request/ACK header repeats. */
    uint8_t ack_seen[(YUDI_HFI_CONTRACT_MAX_SEQUENCE + 1u) / 8u];
} YudiHfiContract;

/* Zeroes *state and selects STAGE31 or STAGE32. */
int yudi_hfi_contract_init(YudiHfiContract *state, unsigned stage);

/* Binds a nonzero 16-byte boot session to the state before release/init.
 * Binding is one-shot; zero/all-zero sessions and rebinding are rejected. */
int yudi_hfi_contract_bind_session(
    YudiHfiContract *state,
    const uint8_t session[YUDI_HFI_CONTRACT_SESSION_BYTES]);

/* Records one stage31 CM3 release + FW_INIT completion.  Rejects a second
 * release, an unbound session and any HFI fields already present in the state
 * itself; a protocol failure poisons the state.  On success the state carries
 * a session-bound stage31 digest usable only by stage32_init. */
int yudi_hfi_contract_stage31_release(YudiHfiContract *state,
                                      uint32_t cm3_reset_readback,
                                      uint32_t fw_init_result);

/* Reads the session-bound stage31 digest produced by stage31_release(). */
int yudi_hfi_contract_stage31_digest(const YudiHfiContract *state,
                                     uint64_t *out);

/* Stage32 prerequisite and HFI INIT record.  Requires fw_ready plus the same
 * session bound to this state and the stage31 digest emitted for that session;
 * a bare boolean is not trusted.  Also requires a valid table/extent and
 * STATUS bit0.  HFI INIT is one-time; a failed or repeated attempt poisons the
 * state.  Stage31 state is refused with ERR_STAGE and no HFI field is changed. */
int yudi_hfi_contract_stage32_init(
    YudiHfiContract *state, unsigned fw_ready,
    const uint8_t session[YUDI_HFI_CONTRACT_SESSION_BYTES],
    uint64_t stage31_digest, const YudiHfiTable *table, uint32_t table_iova,
    size_t extent_bytes, uint32_t hfi_status);

/* Publishes one stage32 request header.  Requires HFI INIT ready, no pending
 * request, type CMD (other types return ERR_TYPE, not ERR_ACK) and a sequence
 * that advances modulo 4095 without rolling back.  Sequence 0 is only accepted
 * immediately after 4094. */
int yudi_hfi_contract_stage32_request(YudiHfiContract *state,
                                      uint32_t request_header);

/* Consumes one ACK for the pending stage32 request.  Rejects out-of-range
 * lengths, mismatched ACK/request headers or id, duplicate ACK headers (a
 * per-sequence history bitmap rejects replays across the 4095 wrap), outer or
 * echoed sequence mismatch/rollback and nonzero firmware results.  Each ACK
 * sequence may be consumed only once per state; a legitimate second cycle
 * over the 4095-sequence space requires a new session/state.  Output is
 * written only on success. */
int yudi_hfi_contract_stage32_ack(YudiHfiContract *state, const uint32_t *ack,
                                  unsigned dwords, YudiHfiGen7Ack *out);

#ifdef __cplusplus
}
#endif
#endif
