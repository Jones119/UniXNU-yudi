/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 explicit authorization gate (Metal provider / Turnip / GOP present).
 *
 * Every stage 9 entry that could reach a user client, a Turnip handshake or a
 * scanout write takes this gate. A zero-initialized gate and every gate returned
 * by yudi_stage9_gate_init() are read-only: init never arms it, and there is no
 * boot-arg, environment variable, default grant or in-tree caller that grants a
 * domain. Grants are one-shot; a revoked gate is terminal.
 *
 * The token only separates an explicit integration call from an accidental one.
 * It is not a privilege boundary and grants no hardware evidence: a granted bit
 * still needs a real backend and the device-side preconditions from the plan.
 */
#ifndef YUDI_STAGE9_AUTHORITY_H
#define YUDI_STAGE9_AUTHORITY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_STAGE9_GATE_MAGIC UINT32_C(0x59394147) /* "Y9AG" */
#define YUDI_STAGE9_GATE_VERSION 1u
#define YUDI_STAGE9_AUTH_MAGIC UINT32_C(0x59394141) /* "Y9AA" */
#define YUDI_STAGE9_AUTH_VERSION 1u
#define YUDI_STAGE9_AUTH_TOKEN UINT32_C(0x59394154) /* "Y9AT" */
#define YUDI_STAGE9_AUTH_SIZE 24u

/* IOGPU provider / user client open, queue and submission. */
#define YUDI_STAGE9_DOMAIN_METAL (UINT32_C(1) << 0)
/* Turnip ABI handshake only; no Vulkan driver is started by this bit. */
#define YUDI_STAGE9_DOMAIN_TURNIP (UINT32_C(1) << 1)
/* GPU -> GOP surface handoff and flip; no default backend exists. */
#define YUDI_STAGE9_DOMAIN_PRESENT (UINT32_C(1) << 2)
#define YUDI_STAGE9_DOMAIN_ALL \
    (YUDI_STAGE9_DOMAIN_METAL | YUDI_STAGE9_DOMAIN_TURNIP | \
     YUDI_STAGE9_DOMAIN_PRESENT)

enum {
    YUDI_STAGE9_OK = 0,
    YUDI_STAGE9_ERR_INPUT = -500,
    /* Already armed, revoked or malformed gate object. */
    YUDI_STAGE9_ERR_STATE = -501,
    /* Requested domain not granted; no callback may have run. */
    YUDI_STAGE9_ERR_AUTH = -502,
    /* Bits outside YUDI_STAGE9_DOMAIN_ALL. */
    YUDI_STAGE9_ERR_DOMAIN = -503
};

/* Caller-owned authorization record. Zero initialization is read-only. */
typedef struct {
    uint32_t magic;        /* YUDI_STAGE9_AUTH_MAGIC */
    uint32_t version;      /* YUDI_STAGE9_AUTH_VERSION */
    uint32_t struct_size;  /* YUDI_STAGE9_AUTH_SIZE */
    uint32_t write_enable; /* must be 1 */
    uint32_t domains;      /* nonzero subset of YUDI_STAGE9_DOMAIN_ALL */
    uint32_t token;        /* YUDI_STAGE9_AUTH_TOKEN */
} YudiGpuStage9Auth;

/* Gate state. Domain bits are only ever set by an explicit authorize call.
 *
 * Lifetime: the gate is caller-owned. Every device/presenter/handshake that
 * stores a gate pointer must not outlive it, and the gate must not be reused
 * for a new object after revocation. The modules never copy or refcount it. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t armed;
    uint32_t domains;
    uint32_t granted;
} YudiGpuStage9Gate;

/* Zero-initializes virgin storage and stamps magic/version. Never arms. A
 * stamped object is left untouched, so revocation cannot be undone by init. */
void yudi_stage9_gate_init(YudiGpuStage9Gate *gate);

/* Grants the requested domains once. A repeated call, an armed gate or a
 * revoked gate returns STATE and keeps the existing grant unchanged. */
int yudi_stage9_gate_authorize(YudiGpuStage9Gate *gate,
                               const YudiGpuStage9Auth *auth);

/* 1 only when the gate is armed and every requested bit is granted. */
int yudi_stage9_gate_domain(const YudiGpuStage9Gate *gate,
                            uint32_t domain_mask);

/* 1 only when at least one domain bit is granted; diagnostic only. */
unsigned yudi_stage9_gate_armed(const YudiGpuStage9Gate *gate);

/* Clears the grant. A revoked gate stays read-only and cannot be re-armed. */
int yudi_stage9_gate_revoke(YudiGpuStage9Gate *gate);

#ifdef __cplusplus
}
#endif
#endif
