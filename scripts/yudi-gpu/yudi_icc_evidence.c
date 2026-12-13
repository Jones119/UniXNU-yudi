#include "yudi_icc_evidence.h"
#include "yudi_session_id.h"

int yudi_ie_parse_session(const char *text,
                          uint8_t out[YUDI_IE_SESSION_BYTES])
{
    int rc = yudi_session_id_parse(text, out);
    if (rc == YUDI_SESSION_ERR_INPUT) return YUDI_IE_ERR_INPUT;
    if (rc == YUDI_SESSION_ERR_FORMAT) return YUDI_IE_ERR_SESSION;
    return YUDI_IE_OK;
}

int yudi_ie_bind_session(YudiProviderLedger *l, const char *text)
{
    uint8_t session[YUDI_IE_SESSION_BYTES];
    int rc;
    if (!l || !text) return YUDI_IE_ERR_INPUT;
    rc = yudi_ie_parse_session(text, session);
    if (rc != 0) return rc;
    rc = yudi_pl_bind_session(l, session);
    if (rc == YUDI_PL_ERR_STATE) return YUDI_IE_ERR_SESSION;
    return rc == 0 ? YUDI_IE_OK : YUDI_IE_ERR_INPUT;
}

int yudi_ie_floor_read(YudiProviderLedger *l, uint32_t node_id,
                       uint32_t sequence, unsigned read_ok,
                       uint64_t avg_kbps, uint64_t peak_kbps,
                       unsigned confirmed)
{
    int rc;
    if (!l || read_ok > 1 || confirmed > 1 || (!read_ok && confirmed))
        return YUDI_IE_ERR_INPUT;
    if (!l->session_bound) return YUDI_IE_ERR_SESSION;
    if (!sequence) return YUDI_IE_ERR_STALE;
    if (!read_ok) {
        rc = yudi_pl_revoke_floor_read(l, node_id, sequence);
        if (rc == YUDI_PL_ERR_STALE) return YUDI_IE_ERR_STALE;
        if (rc == YUDI_PL_ERR_INPUT) return YUDI_IE_ERR_INPUT;
        return rc == 0 ? YUDI_IE_ERR_READ : YUDI_IE_ERR_STATE;
    }
    if (sequence <= l->last_evidence_sequence) return YUDI_IE_ERR_STALE;
    rc = yudi_pl_set_observed_floor(l, node_id, avg_kbps, peak_kbps,
                                    sequence);
    if (rc == YUDI_PL_ERR_STALE) return YUDI_IE_ERR_STALE;
    if (rc != 0) return YUDI_IE_ERR_STATE;
    l->last_evidence_sequence = sequence;
    if (confirmed) {
        rc = yudi_pl_floor_runtime_observed(l, node_id, 1);
        if (rc != 0) return YUDI_IE_ERR_STATE;
    }
    (void)yudi_pl_invalidate_sync(l);
    return YUDI_IE_OK;
}

int yudi_ie_observe_commit(YudiProviderLedger *l,
                           YudiPlPlatformEvidence *evidence)
{
    int rc;
    if (!l || !evidence) return YUDI_IE_ERR_INPUT;
    if (!l->session_bound) return YUDI_IE_ERR_SESSION;
    for (unsigned i = 0; i < YUDI_IE_SESSION_BYTES; ++i)
        if (evidence->boot_session[i] != l->boot_session[i])
            return YUDI_IE_ERR_SESSION;
    rc = yudi_pl_observe_commit(l, evidence);
    if (rc == YUDI_PL_ERR_STALE && evidence->read_sequence &&
        evidence->read_sequence <= l->last_evidence_sequence)
        return YUDI_IE_ERR_STALE;
    return rc;
}
