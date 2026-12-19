/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only stage31/stage32 board archive entry contract for XNU.
 *
 * The XNU wiring patch weak-imports yudi_gmu31_xnu_stage31() and
 * yudi_gmu31_xnu_stage32() and calls them after bsd_do_post when boot-arg
 * yudi-gmu31-xnu=1 is set. This module is the reference entry adapter for
 * those symbols. It only adapts platform-provided inputs into the S0 gate
 * public API and the HFI contract public API and maps every outcome to a
 * fixed error code. It never writes MMIO/CM3/HFI registers, never performs
 * DDR or SMMU operations, never copies gate policy and never creates a
 * second ticket/evidence decision.
 *
 * Production builds compile without YUDI_GMU31_ARCHIVE_HOST_TEST and resolve
 * the weak XNU provider `yudi_gmu31_xnu_platform_backend(const
 * YudiGmu31ArchiveBackend **)` once on first entry. Without a provider (or
 * with a malformed one) both entry symbols fail closed with
 * YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED / ERR_BACKEND before any callback or
 * gate call. No eligibility or release_ready() bit is changed by this module.
 */
#ifndef YUDI_GMU31_BOARD_ARCHIVE_H
#define YUDI_GMU31_BOARD_ARCHIVE_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_gmu31_gate.h"
#include "yudi_gmu31_hfi_prep.h"
#include "yudi_hfi_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_ARCHIVE_BACKEND_VERSION 1u
/* v2 added firmware_len/firmware to the stage32 input; the entry rejects any
 * other version with ERR_BACKEND and also checks struct_size exactly. */
#define YUDI_GMU31_ARCHIVE_INPUT_VERSION 2u
#define YUDI_GMU31_ARCHIVE_SESSION_BYTES 16u

/* Fixed ABI return codes for the weak entry symbols. Only OK is success; the
 * XNU caller treats every nonzero value as retained and never retries. */
enum {
    YUDI_GMU31_ARCHIVE_OK = 0,
    /* boot-arg yudi-gmu31-xnu=1 was not observed as exactly 1. */
    YUDI_GMU31_ARCHIVE_ERR_DISABLED = -1,
    /* No board archive backend is registered (production default). */
    YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED = -2,
    /* Backend reports platform prerequisites are not prepared. */
    YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED = -3,
    /* A prior attempt failed or an order violation retained the session. */
    YUDI_GMU31_ARCHIVE_ERR_RETAINED = -4,
    /* The one-shot entry already completed successfully. */
    YUDI_GMU31_ARCHIVE_ERR_REPEAT = -5,
    /* stage32 was entered before successful stage31. */
    YUDI_GMU31_ARCHIVE_ERR_ORDER = -6,
    /* stage32 session differs from the stage31-bound session. */
    YUDI_GMU31_ARCHIVE_ERR_SESSION = -7,
    /* stage32 digest differs from the stage31-bound digest. */
    YUDI_GMU31_ARCHIVE_ERR_DIGEST = -8,
    /* Backend missing/malformed or returned an unusable input. */
    YUDI_GMU31_ARCHIVE_ERR_BACKEND = -9,
    /* S0 gate returned OK but its result could not produce a stage31 token. */
    YUDI_GMU31_ARCHIVE_ERR_RESULT = -10,
    /* Fixed mapping of YUDI_GMU31_GATE_ERR_* from the S0 gate API. */
    YUDI_GMU31_ARCHIVE_ERR_GATE_INPUT = -20,
    YUDI_GMU31_ARCHIVE_ERR_GATE_TICKET = -21,
    YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_SEAL = -22,
    YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_NOT_READY = -23,
    YUDI_GMU31_ARCHIVE_ERR_GATE_MAPPING = -24,
    YUDI_GMU31_ARCHIVE_ERR_GATE_LOCAL = -25,
    YUDI_GMU31_ARCHIVE_ERR_GATE_BLOCKED = -26,
    YUDI_GMU31_ARCHIVE_ERR_GATE_UNKNOWN = -27,
    /* HFI contract stage32 initialization/request/ACK failure. */
    YUDI_GMU31_ARCHIVE_ERR_STAGE32_HFI = -28,
    /* yudi_gmu31_hfi_prep() rejected the firmware name, table IOVA/extent,
     * table layout or a non-empty queue. Checked before any HFI INIT record. */
    YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP = -29
};

/* Stage32 inputs are observed by the platform backend. They carry no write
 * capability; the adapter only hands already-read values to
 * yudi_gmu31_hfi_prep() and the HFI contract for validation. ack[] holds the
 * outer ACK and echoed request/result words. firmware_len/firmware are the
 * exact observed "gmu_gen70000.bin" name; the adapter never substitutes one. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint8_t session[YUDI_GMU31_ARCHIVE_SESSION_BYTES];
    uint64_t stage31_digest;
    YudiHfiTable table;
    uint32_t table_iova;
    size_t extent_bytes;
    uint32_t hfi_status;
    uint32_t request_header;
    uint32_t ack[YUDI_HFI_CONTRACT_MAX_ACK_DWORDS];
    unsigned ack_dwords;
    uint32_t firmware_len;
    char firmware[YUDI_GMU31_HFI_PREP_MAX_FIRMWARE];
} YudiGmu31ArchiveStage32Input;

/* Board-provided platform backend. Every callback is mandatory. Per boot the
 * adapter calls boot_arg_enabled at most once (first entry attempt, cached
 * disabled state). platform_prepared is checked once on initial stage31 entry
 * and again on the first stage32 entry after successful stage31; retained,
 * repeat and re-entrant entries never call it. Stage31 then calls
 * stage31_request; stage32 calls stage32_inputs. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    void *cookie;
    /* Must return exactly 1 only when boot-arg yudi-gmu31-xnu=1 was parsed. */
    int (*boot_arg_enabled)(void *cookie);
    /* Must return exactly 1 only after real platform prerequisites are ready;
     * checked before stage31 gate and re-checked before stage32 inputs/HFI. */
    int (*platform_prepared)(void *cookie);
    /* Returns 0 with a platform-owned gate request pointer on success. */
    int (*stage31_request)(void *cookie,
                           const YudiGmu31GateRequest **out_request);
    /* Fills already-observed stage32 HFI inputs; returns 0 on success. */
    int (*stage32_inputs)(void *cookie,
                          YudiGmu31ArchiveStage32Input *out_inputs);
} YudiGmu31ArchiveBackend;

/* The two weak-imported XNU archive entry symbols. Parameters: none.
 * Calling convention: C linkage, global default visibility, one strong
 * definition per final link; the XNU side declares them weak_import.
 * Return: 0 only on complete success, otherwise one fixed negative code from
 * the enum above. Both entries are one-shot per boot; any failure retains the
 * session and forbids retry.
 *
 * stage32 is reachable only after stage31 returned OK in the same boot. It
 * then requires the platform to be prepared, the same nonzero session and the
 * exact stage31 digest, a passing yudi_gmu31_hfi_prep() input (firmware name,
 * table IOVA/extent, contract layout, empty rings), one HFI INIT record and
 * one matching ACK. It never enters SMMU/CP/ZAP and never changes an
 * eligibility or release_ready() value. */
#if defined(__GNUC__) || defined(__clang__)
#define YUDI_GMU31_ARCHIVE_ABI __attribute__((visibility("default")))
#else
#define YUDI_GMU31_ARCHIVE_ABI
#endif

YUDI_GMU31_ARCHIVE_ABI int yudi_gmu31_xnu_stage31(void);
YUDI_GMU31_ARCHIVE_ABI int yudi_gmu31_xnu_stage32(void);

/* Function table matching the S0 gate public API exactly. Production always
 * uses the real gate symbols; only the host-test seam can substitute fakes. */
typedef struct {
    int (*ticket_prepare)(const YudiGmu31GateRequest *,
                          YudiGmu31ReleaseTicket *, YudiGmuResult *);
    int (*ticket_check)(YudiGmu31ReleaseTicket *,
                        const YudiGmu31GateRequest *, YudiGmuResult *);
    int (*start_checked)(YudiGmu31ReleaseTicket *,
                         const YudiGmu31GateRequest *, YudiGmuResult *);
} YudiGmu31ArchiveGateOps;

#if defined(YUDI_GMU31_ARCHIVE_HOST_TEST)
/* Host-test-only seam. Never compiled into production objects. */

/* Copies and installs a host fake backend and optional gate ops (NULL uses
 * the real S0 gate symbols). Resets one-shot state. */
int yudi_gmu31_archive_test_register(
    const YudiGmu31ArchiveBackend *backend,
    const YudiGmu31ArchiveGateOps *gate_ops);
/* Clears host registration and one-shot state. */
void yudi_gmu31_archive_test_reset(void);
/* Reports how many times the stage32 entry reached the HFI contract: init
 * counts the stage32 contract-state initialization that gates every subsequent
 * call, request/ack count actual request/ack calls. A stage32 rejected before
 * the contract must leave all three at zero. */
int yudi_gmu31_archive_test_hfi_calls(unsigned *init_calls,
                                      unsigned *request_calls,
                                      unsigned *ack_calls);
#endif

#ifdef __cplusplus
}
#endif
#endif
