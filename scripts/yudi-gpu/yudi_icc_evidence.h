/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Boot-session and read-sequence binding for offline ICC evidence.
 * This module authenticates neither XNU nor the MMIO reader. Callers must
 * provide evidence produced by the intended read-only platform backend. */
#ifndef YUDI_ICC_EVIDENCE_H
#define YUDI_ICC_EVIDENCE_H

#include <stdint.h>
#include "yudi_provider_ledger.h"
#include "yudi_session_id.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_IE_SESSION_BYTES YUDI_SESSION_ID_BYTES

enum {
    YUDI_IE_OK = 0,
    YUDI_IE_ERR_INPUT = -40,
    YUDI_IE_ERR_SESSION = -41,
    YUDI_IE_ERR_STALE = -42,
    YUDI_IE_ERR_READ = -43,
    YUDI_IE_ERR_STATE = -44,
};

typedef struct {
    uint8_t boot_session[YUDI_IE_SESSION_BYTES];
    uint32_t read_sequence;
} YudiIccEvidenceIdentity;

/* Parse exactly 8-4-4-4-12 hexadecimal UUID text. The all-zero UUID is invalid. */
int yudi_ie_parse_session(const char *text,
                          uint8_t out[YUDI_IE_SESSION_BYTES]);

/* Bind one ledger to a boot session. Rebinding to the same UUID is idempotent;
 * changing the UUID is rejected even after a failed read. */
int yudi_ie_bind_session(YudiProviderLedger *, const char *text);

/* Record one completed floor read for a node. sequence must be new for this
 * boot. read_ok==0 revokes the old floor and all prior sync evidence. When
 * confirmed!=0, the caller separately asserts that the value is a runtime
 * observation from this boot; this API does not verify that assertion. */
int yudi_ie_floor_read(YudiProviderLedger *, uint32_t node_id,
                       uint32_t sequence, unsigned read_ok,
                       uint64_t avg_kbps, uint64_t peak_kbps,
                       unsigned confirmed);

/* Validate the evidence identity and sequence before invoking the conservative
 * ledger commit gate. A rejected or unsuccessful attempt revokes old sync. */
int yudi_ie_observe_commit(YudiProviderLedger *,
                           YudiPlPlatformEvidence *);

#ifdef __cplusplus
}
#endif
#endif
