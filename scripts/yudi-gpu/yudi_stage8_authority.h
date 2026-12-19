/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 8 explicit write-authorization gate (SMMU / ZAP / CP / FENCE).
 *
 * Every stage 8 write entry point takes this gate and refuses with
 * YUDI_STAGE8_ERR_AUTH before any callback when the requested domain bit is not
 * granted. A zero-initialized gate, and any gate created by
 * yudi_stage8_gate_init(), is read-only: init never arms it, there is no
 * boot-arg, environment variable, default grant or in-tree caller that
 * authorizes a domain. Authorization is one-shot per gate: a second authorize
 * call is STATE, so a refusal cannot be laundered into a later write.
 *
 * The token and sizes only separate an explicit integration call from an
 * accidental one; like every other host contract in this tree they are not a
 * privilege boundary and not hardware attestation. Granting a bit here does not
 * make a write safe: the caller must still supply the real backend, board
 * geometry and ownership evidence.
 */
#ifndef YUDI_STAGE8_AUTHORITY_H
#define YUDI_STAGE8_AUTHORITY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_STAGE8_GATE_MAGIC UINT32_C(0x59384147) /* "Y8AG" */
#define YUDI_STAGE8_GATE_VERSION 1u
#define YUDI_STAGE8_AUTH_MAGIC UINT32_C(0x59384141) /* "Y8AA" */
#define YUDI_STAGE8_AUTH_VERSION 1u
#define YUDI_STAGE8_AUTH_TOKEN UINT32_C(0x59384154) /* "Y8AT" */
#define YUDI_STAGE8_AUTH_SIZE 24u

#define YUDI_STAGE8_DOMAIN_SMMU (UINT32_C(1) << 0)
#define YUDI_STAGE8_DOMAIN_ZAP (UINT32_C(1) << 1)
#define YUDI_STAGE8_DOMAIN_CP (UINT32_C(1) << 2)
#define YUDI_STAGE8_DOMAIN_FENCE (UINT32_C(1) << 3)
#define YUDI_STAGE8_DOMAIN_ALL \
    (YUDI_STAGE8_DOMAIN_SMMU | YUDI_STAGE8_DOMAIN_ZAP | \
     YUDI_STAGE8_DOMAIN_CP | YUDI_STAGE8_DOMAIN_FENCE)

enum {
    YUDI_STAGE8_OK = 0,
    YUDI_STAGE8_ERR_INPUT = -400,
    /* Already armed, revoked gate or a malformed gate object. */
    YUDI_STAGE8_ERR_STATE = -401,
    /* The requested domain is not granted; no callback may have run. */
    YUDI_STAGE8_ERR_AUTH = -402,
    /* Domain bits outside YUDI_STAGE8_DOMAIN_ALL. */
    YUDI_STAGE8_ERR_DOMAIN = -403
};

/* Caller-owned authorization record. Zero initialization is read-only. */
typedef struct {
    uint32_t magic;        /* YUDI_STAGE8_AUTH_MAGIC */
    uint32_t version;      /* YUDI_STAGE8_AUTH_VERSION */
    uint32_t struct_size;  /* YUDI_STAGE8_AUTH_SIZE */
    uint32_t write_enable; /* must be 1 */
    uint32_t domains;      /* subset of YUDI_STAGE8_DOMAIN_ALL, nonzero */
    uint32_t token;        /* YUDI_STAGE8_AUTH_TOKEN */
} YudiGpuStage8Auth;

/* Gate state. Domain bits are only ever set by an explicit authorize call. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t armed;
    uint32_t domains;
    uint32_t granted;
} YudiGpuStage8Gate;

/* Zero-initialize virgin storage and stamp magic/version. Never arms. A
 * stamped gate object (armed or revoked) is left untouched: revocation is
 * terminal, so only zeroed storage can be initialized again. */
void yudi_stage8_gate_init(YudiGpuStage8Gate *gate);

/* Grant the requested domains once. Requires the documented
 * magic/version/struct_size/write_enable/token and a nonzero domain subset. A
 * repeated call, an armed gate or a revoked gate is STATE and leaves the
 * existing grant untouched, so a caller cannot widen a grant. */
int yudi_stage8_gate_authorize(YudiGpuStage8Gate *gate,
                               const YudiGpuStage8Auth *auth);

/* 1 only when the gate is armed and every requested bit is granted. A refusal
 * performs no callback and grants nothing; the query is read-only so it leaves
 * the gate untouched. */
int yudi_stage8_gate_domain(const YudiGpuStage8Gate *gate,
                            uint32_t domain_mask);

/* 1 only when at least one domain bit is granted. Diagnostic only: it never
 * authorizes a specific domain. */
unsigned yudi_stage8_gate_armed(const YudiGpuStage8Gate *gate);

/* Clear the grant. A revoked gate stays read-only and cannot be re-armed. */
int yudi_stage8_gate_revoke(YudiGpuStage8Gate *gate);

#ifdef __cplusplus
}
#endif
#endif
