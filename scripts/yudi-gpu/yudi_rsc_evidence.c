#include "yudi_rsc_evidence.h"

int yudi_rsc_evidence_classify(uint32_t control, uint32_t status,
                               uint32_t enabled, uint32_t wait_mask,
                               uint32_t complete_status_mask,
                               uint32_t read_sequence, YudiRscEvidence *out)
{
    if (!out) return -1;
    out->control = control;
    out->status = status;
    out->enabled = enabled;
    out->wait_mask = wait_mask;
    out->complete_status_mask = complete_status_mask;
    out->read_sequence = read_sequence;
    out->activity = enabled ? YUDI_RSC_TCS_ENABLED_UNKNOWN
                            : YUDI_RSC_TCS_IDLE;
    out->ownership = YUDI_RSC_OWNER_UNKNOWN;
    out->freshness = YUDI_RSC_FRESH_UNKNOWN;
    out->completion = complete_status_mask
                          ? YUDI_RSC_COMPLETION_HAS_COMPLETE_BITS
                          : YUDI_RSC_COMPLETION_UNKNOWN;
    return 0;
}

int yudi_rsc_evidence_sequence(uint32_t sequence, uint32_t previous_sequence,
                               unsigned changed, unsigned read_failed,
                               YudiRscEvidence *out)
{
    if (!out) return -1;
    if (read_failed) return YUDI_RSC_EVIDENCE_READ_FAILURE;
    if (sequence <= previous_sequence)
        return YUDI_RSC_EVIDENCE_STALE_SEQUENCE;
    out->read_sequence = sequence;
    out->freshness = changed ? YUDI_RSC_FRESH_UNKNOWN
                             : YUDI_RSC_FRESH_READ_STABLE_ONLY;
    return 0;
}
