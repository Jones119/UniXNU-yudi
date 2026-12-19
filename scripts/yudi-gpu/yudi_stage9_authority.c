/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_stage9_authority.h"

static void stage9_zero(void *destination, unsigned bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

void yudi_stage9_gate_init(YudiGpuStage9Gate *gate)
{
    if (!gate) return;
    /* A stamped object (armed or revoked) is never re-stamped. */
    if (gate->magic == YUDI_STAGE9_GATE_MAGIC) return;
    stage9_zero(gate, (unsigned)sizeof(*gate));
    gate->magic = YUDI_STAGE9_GATE_MAGIC;
    gate->version = YUDI_STAGE9_GATE_VERSION;
    gate->armed = 0u;
    gate->domains = 0u;
    gate->granted = 0u;
}

int yudi_stage9_gate_authorize(YudiGpuStage9Gate *gate,
                               const YudiGpuStage9Auth *auth)
{
    if (!gate || !auth) return YUDI_STAGE9_ERR_INPUT;
    if (gate->magic != YUDI_STAGE9_GATE_MAGIC ||
        gate->version != YUDI_STAGE9_GATE_VERSION)
        return YUDI_STAGE9_ERR_STATE;
    /* A revoked gate carries armed==0 with granted!=0; it is not fresh and
     * must not be re-armed, so a refusal cannot be laundered into a grant. */
    if (gate->granted) return YUDI_STAGE9_ERR_STATE;
    if (auth->magic != YUDI_STAGE9_AUTH_MAGIC ||
        auth->version != YUDI_STAGE9_AUTH_VERSION ||
        auth->struct_size != YUDI_STAGE9_AUTH_SIZE ||
        auth->write_enable != 1u || auth->token != YUDI_STAGE9_AUTH_TOKEN)
        return YUDI_STAGE9_ERR_AUTH;
    if (!auth->domains || (auth->domains & ~YUDI_STAGE9_DOMAIN_ALL) != 0u)
        return YUDI_STAGE9_ERR_DOMAIN;
    gate->armed = 1u;
    gate->domains = auth->domains;
    gate->granted = 1u;
    return YUDI_STAGE9_OK;
}

int yudi_stage9_gate_domain(const YudiGpuStage9Gate *gate,
                            uint32_t domain_mask)
{
    if (!gate || !domain_mask || (domain_mask & ~YUDI_STAGE9_DOMAIN_ALL) != 0u)
        return 0;
    if (gate->magic != YUDI_STAGE9_GATE_MAGIC ||
        gate->version != YUDI_STAGE9_GATE_VERSION)
        return 0;
    if (!gate->armed || (gate->domains & domain_mask) != domain_mask)
        return 0;
    return 1;
}

unsigned yudi_stage9_gate_armed(const YudiGpuStage9Gate *gate)
{
    if (!gate || gate->magic != YUDI_STAGE9_GATE_MAGIC ||
        gate->version != YUDI_STAGE9_GATE_VERSION)
        return 0u;
    return gate->armed ? 1u : 0u;
}

int yudi_stage9_gate_revoke(YudiGpuStage9Gate *gate)
{
    if (!gate) return YUDI_STAGE9_ERR_INPUT;
    if (gate->magic != YUDI_STAGE9_GATE_MAGIC ||
        gate->version != YUDI_STAGE9_GATE_VERSION)
        return YUDI_STAGE9_ERR_STATE;
    gate->armed = 0u;
    gate->domains = 0u;
    /* granted stays set: revocation is terminal for this object. */
    gate->granted = 1u;
    return YUDI_STAGE9_OK;
}
