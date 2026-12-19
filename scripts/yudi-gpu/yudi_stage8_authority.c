/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_stage8_authority.h"

static void gate_zero(void *destination, unsigned bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

void yudi_stage8_gate_init(YudiGpuStage8Gate *gate)
{
    if (!gate) return;
    /* init only prepares virgin storage. A stamped object (armed or revoked)
     * is left alone, so a revoke cannot be undone by re-initializing. */
    if (gate->magic == YUDI_STAGE8_GATE_MAGIC) return;
    gate_zero(gate, (unsigned)sizeof(*gate));
    gate->magic = YUDI_STAGE8_GATE_MAGIC;
    gate->version = YUDI_STAGE8_GATE_VERSION;
    gate->armed = 0u;
    gate->domains = 0u;
}

int yudi_stage8_gate_authorize(YudiGpuStage8Gate *gate,
                               const YudiGpuStage8Auth *auth)
{
    if (!gate || !auth) return YUDI_STAGE8_ERR_INPUT;
    if (gate->magic != YUDI_STAGE8_GATE_MAGIC ||
        gate->version != YUDI_STAGE8_GATE_VERSION)
        return YUDI_STAGE8_ERR_STATE;
    /* A revoked gate carries armed==0 with granted!=0; it is not a fresh gate
     * and must not be re-armed. */
    if (gate->granted) return YUDI_STAGE8_ERR_STATE;
    if (auth->magic != YUDI_STAGE8_AUTH_MAGIC ||
        auth->version != YUDI_STAGE8_AUTH_VERSION ||
        auth->struct_size != YUDI_STAGE8_AUTH_SIZE ||
        auth->write_enable != 1u || auth->token != YUDI_STAGE8_AUTH_TOKEN)
        return YUDI_STAGE8_ERR_AUTH;
    if (!auth->domains || (auth->domains & ~YUDI_STAGE8_DOMAIN_ALL) != 0u)
        return YUDI_STAGE8_ERR_DOMAIN;
    gate->armed = 1u;
    gate->domains = auth->domains;
    gate->granted = 1u;
    return YUDI_STAGE8_OK;
}

int yudi_stage8_gate_domain(const YudiGpuStage8Gate *gate,
                            uint32_t domain_mask)
{
    if (!gate || !domain_mask || (domain_mask & ~YUDI_STAGE8_DOMAIN_ALL) != 0u)
        return 0;
    if (gate->magic != YUDI_STAGE8_GATE_MAGIC ||
        gate->version != YUDI_STAGE8_GATE_VERSION)
        return 0;
    if (!gate->armed || (gate->domains & domain_mask) != domain_mask)
        return 0;
    return 1;
}

unsigned yudi_stage8_gate_armed(const YudiGpuStage8Gate *gate)
{
    if (!gate || gate->magic != YUDI_STAGE8_GATE_MAGIC ||
        gate->version != YUDI_STAGE8_GATE_VERSION)
        return 0u;
    return gate->armed ? 1u : 0u;
}

int yudi_stage8_gate_revoke(YudiGpuStage8Gate *gate)
{
    if (!gate) return YUDI_STAGE8_ERR_INPUT;
    if (gate->magic != YUDI_STAGE8_GATE_MAGIC ||
        gate->version != YUDI_STAGE8_GATE_VERSION)
        return YUDI_STAGE8_ERR_STATE;
    gate->armed = 0u;
    gate->domains = 0u;
    /* granted stays set: a revoked gate is terminal for this object, so even a
     * never-armed gate cannot be authorized after an explicit revoke. */
    gate->granted = 1u;
    return YUDI_STAGE8_OK;
}
