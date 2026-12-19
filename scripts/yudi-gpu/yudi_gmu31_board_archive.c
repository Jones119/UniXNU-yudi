/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only stage31/stage32 board archive entry adapter for XNU.
 * Freestanding: no libc, no IOKit, no MMIO and no CM3/HFI register write.
 * All release decisions stay in the S0 gate; all HFI boundary checks stay in
 * the HFI contract. This file only maps inputs/results and fixed error codes. */
#include "yudi_gmu31_board_archive.h"

/* Production platform provider (XNU glue). Absent in host/standalone builds;
 * when present it must return a valid, platform-owned backend. Resolution is
 * lazy and only for the production path: host tests register explicitly and
 * never consult the weak provider. */
#if defined(__APPLE__)
#define YUDI_GMU31_ARCHIVE_WEAK_IMPORT __attribute__((weak_import))
#elif defined(__GNUC__) || defined(__clang__)
#define YUDI_GMU31_ARCHIVE_WEAK_IMPORT __attribute__((weak))
#else
#define YUDI_GMU31_ARCHIVE_WEAK_IMPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif
extern int yudi_gmu31_xnu_platform_backend(
    const YudiGmu31ArchiveBackend **out) YUDI_GMU31_ARCHIVE_WEAK_IMPORT;
#ifdef __cplusplus
}
#endif

typedef enum {
    ARCHIVE_PHASE_IDLE = 0,
    /* Set before the one-time boot-arg callback so a re-entrant entry during
     * that callback cannot recurse or observe the precondition twice. */
    ARCHIVE_PHASE_ENTRY_BUSY = 1,
    ARCHIVE_PHASE_DISABLED = 2,
    /* Also covers stage31 after platform_prepared until gate/token success. */
    ARCHIVE_PHASE_STAGE31_RETAINED = 3,
    ARCHIVE_PHASE_STAGE31_DONE = 4,
    /* Also covers stage32 after inputs/HFI begins until success. */
    ARCHIVE_PHASE_STAGE32_RETAINED = 5,
    ARCHIVE_PHASE_STAGE32_DONE = 6
} ArchivePhase;

typedef struct {
    unsigned phase;
    uint8_t session[YUDI_GMU31_ARCHIVE_SESSION_BYTES];
    uint64_t stage31_digest;
} ArchiveState;

static ArchiveState g_archive_state;
static unsigned g_archive_has_backend;
static unsigned g_archive_has_gate_ops;
static YudiGmu31ArchiveBackend g_archive_backend;
static YudiGmu31ArchiveGateOps g_archive_gate_ops;

#if defined(YUDI_GMU31_ARCHIVE_HOST_TEST)
/* Host-test observation only: proves that a rejected stage32 never reaches the
 * HFI contract. Never compiled into production objects. */
static unsigned g_test_hfi_init_calls;
static unsigned g_test_hfi_request_calls;
static unsigned g_test_hfi_ack_calls;
#endif

static const YudiGmu31ArchiveGateOps g_archive_real_gate_ops = {
    yudi_gmu31_ticket_prepare,
    yudi_gmu31_ticket_check,
    yudi_gmu31_start_checked,
};

static void archive_zero(void *destination, size_t bytes)
{
    unsigned char *p = (unsigned char *)destination;
    for (size_t i = 0; i < bytes; ++i) p[i] = 0;
}

static void archive_copy(void *destination, const void *source, size_t bytes)
{
    unsigned char *d = (unsigned char *)destination;
    const unsigned char *s = (const unsigned char *)source;
    for (size_t i = 0; i < bytes; ++i) d[i] = s[i];
}

static int archive_same(const void *a, const void *b, size_t bytes)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    unsigned char diff = 0;
    for (size_t i = 0; i < bytes; ++i) diff |= (unsigned char)(pa[i] ^ pb[i]);
    return diff == 0;
}

static int archive_any_nonzero(const void *bytes, size_t length)
{
    const unsigned char *p = (const unsigned char *)bytes;
    unsigned char bits = 0;
    for (size_t i = 0; i < length; ++i) bits |= p[i];
    return bits != 0;
}

static int archive_backend_valid(const YudiGmu31ArchiveBackend *backend)
{
    if (!backend) return 0;
    if (backend->struct_version != YUDI_GMU31_ARCHIVE_BACKEND_VERSION ||
        backend->struct_size != (uint32_t)sizeof(*backend))
        return 0;
    return backend->boot_arg_enabled && backend->platform_prepared &&
           backend->stage31_request && backend->stage32_inputs;
}

/* Resolve the backend once. Host tests install through the test seam; the
 * production path resolves the weak XNU platform provider. Missing provider
 * fails closed with UNSUPPORTED and changes no state; a present but invalid
 * provider/backend returns ERR_BACKEND without consuming the entry attempt. */
static int archive_resolve_backend(const YudiGmu31ArchiveBackend **out_backend)
{
    if (!g_archive_has_backend) {
        const YudiGmu31ArchiveBackend *provided = NULL;
        if (!yudi_gmu31_xnu_platform_backend)
            return YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED;
        if (yudi_gmu31_xnu_platform_backend(&provided) != 0 || !provided)
            return YUDI_GMU31_ARCHIVE_ERR_BACKEND;
        if (!archive_backend_valid(provided))
            return YUDI_GMU31_ARCHIVE_ERR_BACKEND;
        archive_copy(&g_archive_backend, provided, sizeof(g_archive_backend));
        g_archive_has_backend = 1u;
    }
    if (!archive_backend_valid(&g_archive_backend))
        return YUDI_GMU31_ARCHIVE_ERR_BACKEND;
    if (out_backend) *out_backend = &g_archive_backend;
    return YUDI_GMU31_ARCHIVE_OK;
}

/* Common fail-closed entry checks. Without a backend (test registration or
 * production provider) the entries return UNSUPPORTED before any callback or
 * gate call. Boot-arg is observed only on the first entry attempt. */
static int archive_common_checks(const YudiGmu31ArchiveBackend **out_backend)
{
    return archive_resolve_backend(out_backend);
}

/* One-time boot-arg observation. Caller is in ARCHIVE_PHASE_IDLE; phase is
 * moved to ENTRY_BUSY before the callback so re-entry fails closed. Disabled
 * is cached as a terminal phase and never probes the backend again. */
static int archive_first_entry_boot_arg(
    const YudiGmu31ArchiveBackend *backend)
{
    g_archive_state.phase = ARCHIVE_PHASE_ENTRY_BUSY;
    if (backend->boot_arg_enabled(backend->cookie) != 1) {
        g_archive_state.phase = ARCHIVE_PHASE_DISABLED;
        return YUDI_GMU31_ARCHIVE_ERR_DISABLED;
    }
    return YUDI_GMU31_ARCHIVE_OK;
}

static int archive_map_gate_error(int rc)
{
    switch (rc) {
    case YUDI_GMU31_GATE_OK:
        return YUDI_GMU31_ARCHIVE_OK;
    case YUDI_GMU31_GATE_ERR_INPUT:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_INPUT;
    case YUDI_GMU31_GATE_ERR_TICKET:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_TICKET;
    case YUDI_GMU31_GATE_ERR_ICC_SEAL:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_SEAL;
    case YUDI_GMU31_GATE_ERR_ICC_NOT_READY:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_ICC_NOT_READY;
    case YUDI_GMU31_GATE_ERR_MAPPING:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_MAPPING;
    case YUDI_GMU31_GATE_ERR_LOCAL:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_LOCAL;
    case YUDI_GMU31_GATE_ERR_BLOCKED:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_BLOCKED;
    default:
        return YUDI_GMU31_ARCHIVE_ERR_GATE_UNKNOWN;
    }
}

static const YudiGmu31ArchiveGateOps *archive_gate_ops(void)
{
    if (g_archive_has_gate_ops) return &g_archive_gate_ops;
    return &g_archive_real_gate_ops;
}

YUDI_GMU31_ARCHIVE_ABI int yudi_gmu31_xnu_stage31(void)
{
    const YudiGmu31ArchiveBackend *backend = NULL;
    const YudiGmu31ArchiveGateOps *ops;
    const YudiGmu31GateRequest *request = NULL;
    YudiGmu31ReleaseTicket ticket;
    YudiGmuResult result;
    YudiHfiContract hfi;
    uint8_t session[YUDI_GMU31_ARCHIVE_SESSION_BYTES];
    uint64_t digest = 0;
    int rc;

    rc = archive_common_checks(&backend);
    if (rc != YUDI_GMU31_ARCHIVE_OK) return rc;

    if (g_archive_state.phase == ARCHIVE_PHASE_IDLE) {
        rc = archive_first_entry_boot_arg(backend);
        if (rc != YUDI_GMU31_ARCHIVE_OK) return rc;
        g_archive_state.phase = ARCHIVE_PHASE_STAGE31_RETAINED;
    } else if (g_archive_state.phase == ARCHIVE_PHASE_DISABLED) {
        return YUDI_GMU31_ARCHIVE_ERR_DISABLED;
    } else if (g_archive_state.phase == ARCHIVE_PHASE_STAGE31_DONE ||
               g_archive_state.phase == ARCHIVE_PHASE_STAGE32_DONE) {
        return YUDI_GMU31_ARCHIVE_ERR_REPEAT;
    } else {
        return YUDI_GMU31_ARCHIVE_ERR_RETAINED;
    }

    /* Already retained before platform_prepared: a re-entrant call from that
     * callback returns RETAINED and cannot call boot-arg/prepared/gate twice. */
    if (backend->platform_prepared(backend->cookie) != 1)
        return YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED;

    if (backend->stage31_request(backend->cookie, &request) != 0 || !request)
        return YUDI_GMU31_ARCHIVE_ERR_BACKEND;

    ops = archive_gate_ops();
    archive_zero(&ticket, sizeof(ticket));
    archive_zero(&result, sizeof(result));

    rc = ops->ticket_prepare(request, &ticket, &result);
    if (rc != YUDI_GMU31_GATE_OK) return archive_map_gate_error(rc);

    rc = ops->ticket_check(&ticket, request, &result);
    if (rc != YUDI_GMU31_GATE_OK) return archive_map_gate_error(rc);

    rc = ops->start_checked(&ticket, request, &result);
    if (rc != YUDI_GMU31_GATE_OK) return archive_map_gate_error(rc);

    if (!request->icc_expected) return YUDI_GMU31_ARCHIVE_ERR_RESULT;
    archive_copy(session, request->icc_expected->boot_session,
                 sizeof(session));
    if (!archive_any_nonzero(session, sizeof(session)))
        return YUDI_GMU31_ARCHIVE_ERR_SESSION;

    /* Derive the stage31 digest from the same HFI contract used by stage32;
     * no second hash or policy decision is invented here. */
    rc = yudi_hfi_contract_init(&hfi, YUDI_HFI_CONTRACT_STAGE31);
    if (rc == YUDI_HFI_CONTRACT_OK)
        rc = yudi_hfi_contract_bind_session(&hfi, session);
    if (rc == YUDI_HFI_CONTRACT_OK)
        rc = yudi_hfi_contract_stage31_release(&hfi, 0u,
                                               result.fw_init_result);
    if (rc == YUDI_HFI_CONTRACT_OK)
        rc = yudi_hfi_contract_stage31_digest(&hfi, &digest);
    if (rc != YUDI_HFI_CONTRACT_OK || !digest) {
        if (rc == YUDI_HFI_CONTRACT_ERR_SESSION ||
            rc == YUDI_HFI_CONTRACT_ERR_ARGUMENT)
            return YUDI_GMU31_ARCHIVE_ERR_SESSION;
        return YUDI_GMU31_ARCHIVE_ERR_RESULT;
    }

    archive_copy(g_archive_state.session, session, sizeof(session));
    g_archive_state.stage31_digest = digest;
    g_archive_state.phase = ARCHIVE_PHASE_STAGE31_DONE;
    return YUDI_GMU31_ARCHIVE_OK;
}

YUDI_GMU31_ARCHIVE_ABI int yudi_gmu31_xnu_stage32(void)
{
    const YudiGmu31ArchiveBackend *backend = NULL;
    YudiGmu31ArchiveStage32Input input;
    YudiGmu31HfiPrepInput prep;
    YudiGmu31HfiPrepStatus prep_status;
    YudiHfiContract hfi;
    YudiHfiGen7Ack ack;
    int rc;

    rc = archive_common_checks(&backend);
    if (rc != YUDI_GMU31_ARCHIVE_OK) return rc;

    if (g_archive_state.phase == ARCHIVE_PHASE_IDLE) {
        rc = archive_first_entry_boot_arg(backend);
        if (rc != YUDI_GMU31_ARCHIVE_OK) return rc;
        /* stage32 before successful stage31 is a retained order violation. */
        g_archive_state.phase = ARCHIVE_PHASE_STAGE32_RETAINED;
        return YUDI_GMU31_ARCHIVE_ERR_ORDER;
    }
    if (g_archive_state.phase == ARCHIVE_PHASE_DISABLED)
        return YUDI_GMU31_ARCHIVE_ERR_DISABLED;
    if (g_archive_state.phase == ARCHIVE_PHASE_STAGE32_DONE)
        return YUDI_GMU31_ARCHIVE_ERR_REPEAT;
    if (g_archive_state.phase != ARCHIVE_PHASE_STAGE31_DONE)
        return YUDI_GMU31_ARCHIVE_ERR_RETAINED;

    /* Retain before the stage32 prepared check/callbacks begin: re-entry
     * returns RETAINED instead of recursing, while prepared==0 still fails
     * closed with ERR_NOT_PREPARED. Boot-arg is never re-read here. */
    g_archive_state.phase = ARCHIVE_PHASE_STAGE32_RETAINED;
    if (backend->platform_prepared(backend->cookie) != 1)
        return YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED;

    archive_zero(&input, sizeof(input));
    if (backend->stage32_inputs(backend->cookie, &input) != 0)
        return YUDI_GMU31_ARCHIVE_ERR_BACKEND;
    if (input.struct_version != YUDI_GMU31_ARCHIVE_INPUT_VERSION ||
        input.struct_size != (uint32_t)sizeof(input))
        return YUDI_GMU31_ARCHIVE_ERR_BACKEND;

    if (!archive_same(input.session, g_archive_state.session,
                      YUDI_GMU31_ARCHIVE_SESSION_BYTES))
        return YUDI_GMU31_ARCHIVE_ERR_SESSION;
    if (!input.stage31_digest ||
        input.stage31_digest != g_archive_state.stage31_digest)
        return YUDI_GMU31_ARCHIVE_ERR_DIGEST;

    /* Queue/firmware preparation gate: the platform-observed firmware name,
     * table IOVA/extent, contract layout and empty rings must all pass before
     * an HFI INIT record is even modelled. Nothing is written here; the check
     * runs on the caller's snapshot only. */
    archive_zero(&prep, sizeof(prep));
    prep.struct_version = YUDI_GMU31_HFI_PREP_VERSION;
    prep.struct_size = (uint32_t)sizeof(prep);
    prep.stage = YUDI_HFI_CONTRACT_STAGE32;
    prep.table_iova = input.table_iova;
    /* extent_bytes is a size_t observed by the platform. The prep input takes
     * a 32-bit extent, so an out-of-range value is a preparation failure rather
     * than a silent narrowing. */
    if (input.extent_bytes > (size_t)UINT32_MAX)
        return YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP;
    prep.extent_bytes = (uint32_t)input.extent_bytes;
    prep.firmware_len = input.firmware_len;
    if (input.firmware_len < YUDI_GMU31_HFI_PREP_MAX_FIRMWARE)
        archive_copy(prep.firmware, input.firmware, input.firmware_len + 1u);
    prep.table = &input.table;
    archive_zero(&prep_status, sizeof(prep_status));
    if (yudi_gmu31_hfi_prep(&prep, &prep_status) != YUDI_GMU31_HFI_PREP_OK ||
        prep_status.prepared != 1u)
        return YUDI_GMU31_ARCHIVE_ERR_STAGE32_PREP;

    rc = yudi_hfi_contract_init(&hfi, YUDI_HFI_CONTRACT_STAGE32);
#if defined(YUDI_GMU31_ARCHIVE_HOST_TEST)
    ++g_test_hfi_init_calls;
#endif
    if (rc == YUDI_HFI_CONTRACT_OK)
        rc = yudi_hfi_contract_bind_session(&hfi, input.session);
    if (rc == YUDI_HFI_CONTRACT_OK)
        rc = yudi_hfi_contract_stage32_init(
            &hfi, 1u, input.session, input.stage31_digest, &input.table,
            input.table_iova, input.extent_bytes, input.hfi_status);
    if (rc == YUDI_HFI_CONTRACT_OK) {
        rc = yudi_hfi_contract_stage32_request(&hfi, input.request_header);
#if defined(YUDI_GMU31_ARCHIVE_HOST_TEST)
        ++g_test_hfi_request_calls;
#endif
    }
    if (rc == YUDI_HFI_CONTRACT_OK) {
        rc = yudi_hfi_contract_stage32_ack(&hfi, input.ack,
                                           input.ack_dwords, &ack);
#if defined(YUDI_GMU31_ARCHIVE_HOST_TEST)
        ++g_test_hfi_ack_calls;
#endif
    }
    if (rc != YUDI_HFI_CONTRACT_OK) {
        if (rc == YUDI_HFI_CONTRACT_ERR_SESSION)
            return YUDI_GMU31_ARCHIVE_ERR_SESSION;
        return YUDI_GMU31_ARCHIVE_ERR_STAGE32_HFI;
    }

    g_archive_state.phase = ARCHIVE_PHASE_STAGE32_DONE;
    return YUDI_GMU31_ARCHIVE_OK;
}

#if defined(YUDI_GMU31_ARCHIVE_HOST_TEST)
int yudi_gmu31_archive_test_hfi_calls(unsigned *init_calls,
                                      unsigned *request_calls,
                                      unsigned *ack_calls)
{
    if (init_calls) *init_calls = g_test_hfi_init_calls;
    if (request_calls) *request_calls = g_test_hfi_request_calls;
    if (ack_calls) *ack_calls = g_test_hfi_ack_calls;
    return YUDI_GMU31_ARCHIVE_OK;
}

int yudi_gmu31_archive_test_register(
    const YudiGmu31ArchiveBackend *backend,
    const YudiGmu31ArchiveGateOps *gate_ops)
{
    if (!backend || !archive_backend_valid(backend))
        return YUDI_GMU31_ARCHIVE_ERR_BACKEND;
    if (gate_ops &&
        (!gate_ops->ticket_prepare || !gate_ops->ticket_check ||
         !gate_ops->start_checked))
        return YUDI_GMU31_ARCHIVE_ERR_BACKEND;
    archive_zero(&g_archive_state, sizeof(g_archive_state));
    archive_zero(&g_archive_backend, sizeof(g_archive_backend));
    archive_zero(&g_archive_gate_ops, sizeof(g_archive_gate_ops));
    g_test_hfi_init_calls = 0u;
    g_test_hfi_request_calls = 0u;
    g_test_hfi_ack_calls = 0u;
    archive_copy(&g_archive_backend, backend, sizeof(*backend));
    g_archive_has_backend = 1u;
    if (gate_ops) {
        archive_copy(&g_archive_gate_ops, gate_ops, sizeof(*gate_ops));
        g_archive_has_gate_ops = 1u;
    } else {
        g_archive_has_gate_ops = 0u;
    }
    return YUDI_GMU31_ARCHIVE_OK;
}

void yudi_gmu31_archive_test_reset(void)
{
    archive_zero(&g_archive_state, sizeof(g_archive_state));
    archive_zero(&g_archive_backend, sizeof(g_archive_backend));
    archive_zero(&g_archive_gate_ops, sizeof(g_archive_gate_ops));
    g_test_hfi_init_calls = 0u;
    g_test_hfi_request_calls = 0u;
    g_test_hfi_ack_calls = 0u;
    g_archive_has_backend = 0u;
    g_archive_has_gate_ops = 0u;
}
#endif
