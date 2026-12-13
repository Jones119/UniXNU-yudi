/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Conservative classification of read-only RSC evidence. No MMIO or writes. */
#ifndef YUDI_RSC_EVIDENCE_H
#define YUDI_RSC_EVIDENCE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_RSC_TCS_IDLE = 0,
    YUDI_RSC_TCS_ENABLED_UNKNOWN = 1,
    YUDI_RSC_OWNER_UNKNOWN = 0,
    YUDI_RSC_FRESH_UNKNOWN = 0,
    YUDI_RSC_FRESH_READ_STABLE_ONLY = 1,
    YUDI_RSC_COMPLETION_UNKNOWN = 0,
    YUDI_RSC_COMPLETION_HAS_COMPLETE_BITS = 1,
    YUDI_RSC_EVIDENCE_STALE_SEQUENCE = -1,
    YUDI_RSC_EVIDENCE_READ_FAILURE = -2
};

typedef struct {
    uint32_t control, status, enabled, wait_mask;
    uint32_t complete_status_mask;
    uint32_t read_sequence;
    unsigned activity, ownership, freshness, completion;
} YudiRscEvidence;

/* status is the raw TCS STATUS register. complete_status_mask contains
 * per-command COMPLETE bits already read by the caller. */
int yudi_rsc_evidence_classify(uint32_t control, uint32_t status,
                               uint32_t enabled, uint32_t wait_mask,
                               uint32_t complete_status_mask,
                               uint32_t read_sequence, YudiRscEvidence *);

/* Unchanged repeated reads prove read stability only, not commit freshness. */
int yudi_rsc_evidence_sequence(uint32_t sequence, uint32_t previous_sequence,
                               unsigned changed, unsigned read_failed,
                               YudiRscEvidence *);

#ifdef __cplusplus
}
#endif
#endif
