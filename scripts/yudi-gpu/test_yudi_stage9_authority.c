/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 authorization gate: default read-only, one-shot grant, terminal
 * revocation, no path from init to an armed gate. */
#include "yudi_stage9_authority.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static YudiGpuStage9Auth auth_for(uint32_t domains)
{
    YudiGpuStage9Auth auth;
    auth.magic = YUDI_STAGE9_AUTH_MAGIC;
    auth.version = YUDI_STAGE9_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE9_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE9_AUTH_TOKEN;
    return auth;
}

int main(void)
{
    YudiGpuStage9Gate gate;
    YudiGpuStage9Auth auth;

    /* Zeroed storage is read-only and init never arms it. */
    gate = (YudiGpuStage9Gate){0};
    CHECK(yudi_stage9_gate_armed(&gate) == 0u);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL) == 0);
    yudi_stage9_gate_init(&gate);
    CHECK(gate.magic == YUDI_STAGE9_GATE_MAGIC);
    CHECK(gate.version == YUDI_STAGE9_GATE_VERSION);
    CHECK(yudi_stage9_gate_armed(&gate) == 0u);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL) == 0);

    /* Malformed authorization records are refusals, not partial grants. */
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    auth.magic = 0u;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_AUTH);
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    auth.version = 2u;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_AUTH);
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    auth.struct_size = 20u;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_AUTH);
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    auth.write_enable = 0u;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_AUTH);
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    auth.token = 0u;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_AUTH);
    CHECK(yudi_stage9_gate_armed(&gate) == 0u);

    /* Domain validation: empty and out-of-range sets are refused. */
    auth = auth_for(0u);
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_DOMAIN);
    auth = auth_for(YUDI_STAGE9_DOMAIN_ALL | (UINT32_C(1) << 3));
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_DOMAIN);
    CHECK(yudi_stage9_gate_armed(&gate) == 0u);

    /* One explicit grant arms only the requested domain. */
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_OK);
    CHECK(yudi_stage9_gate_armed(&gate) == 1u);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL) == 1);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_TURNIP) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_PRESENT) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_ALL) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL |
                                          YUDI_STAGE9_DOMAIN_TURNIP) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, 0u) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, UINT32_C(1) << 3) == 0);

    /* A second grant cannot widen or re-arm. */
    auth = auth_for(YUDI_STAGE9_DOMAIN_TURNIP |
                    YUDI_STAGE9_DOMAIN_PRESENT);
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_STATE);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_TURNIP) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_PRESENT) == 0);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL) == 1);

    /* Revocation is terminal for this object, including for init. */
    CHECK(yudi_stage9_gate_revoke(&gate) == YUDI_STAGE9_OK);
    CHECK(yudi_stage9_gate_armed(&gate) == 0u);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL) == 0);
    auth = auth_for(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_STATE);
    yudi_stage9_gate_init(&gate);
    CHECK(yudi_stage9_gate_armed(&gate) == 0u);
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_STATE);

    /* Null and malformed objects never report a grant. */
    CHECK(yudi_stage9_gate_authorize(NULL, &auth) == YUDI_STAGE9_ERR_INPUT);
    CHECK(yudi_stage9_gate_authorize(&gate, NULL) == YUDI_STAGE9_ERR_INPUT);
    CHECK(yudi_stage9_gate_domain(NULL, YUDI_STAGE9_DOMAIN_METAL) == 0);
    CHECK(yudi_stage9_gate_armed(NULL) == 0u);
    CHECK(yudi_stage9_gate_revoke(NULL) == YUDI_STAGE9_ERR_INPUT);
    gate.magic = 0u;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_ERR_STATE);
    CHECK(yudi_stage9_gate_domain(&gate, YUDI_STAGE9_DOMAIN_METAL) == 0);

    printf("PASS: stage9 authorization gate\n");
    return 0;
}
