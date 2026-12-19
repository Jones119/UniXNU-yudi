/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the stage 8 write-authorization gate. No device access. */
#include "yudi_stage8_authority.h"

#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static YudiGpuStage8Auth make_auth(uint32_t domains)
{
    YudiGpuStage8Auth auth;

    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_STAGE8_AUTH_MAGIC;
    auth.version = YUDI_STAGE8_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE8_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE8_AUTH_TOKEN;
    return auth;
}

int main(void)
{
    YudiGpuStage8Gate gate;
    YudiGpuStage8Auth auth;

    /* A zero-initialized gate is read-only. */
    memset(&gate, 0, sizeof(gate));
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_SMMU) == 0);
    CHECK(yudi_stage8_gate_armed(&gate) == 0u);
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_STATE);

    /* init never arms. */
    memset(&gate, 0, sizeof(gate));
    yudi_stage8_gate_init(&gate);
    CHECK(yudi_stage8_gate_armed(&gate) == 0u);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_SMMU) == 0);
    CHECK(yudi_stage8_gate_domain(&gate, 0u) == 0);
    CHECK(yudi_stage8_gate_domain(NULL, YUDI_STAGE8_DOMAIN_SMMU) == 0);
    CHECK(yudi_stage8_gate_authorize(NULL, &auth) == YUDI_STAGE8_ERR_INPUT);
    CHECK(yudi_stage8_gate_authorize(&gate, NULL) == YUDI_STAGE8_ERR_INPUT);

    /* Malformed authorization records are refused before any grant. */
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    auth.magic = 0u;
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_AUTH);
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    auth.version = 2u;
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_AUTH);
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    auth.struct_size = 8u;
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_AUTH);
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    auth.write_enable = 0u;
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_AUTH);
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    auth.token = 0u;
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_AUTH);
    auth = make_auth(0u);
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_DOMAIN);
    auth = make_auth(YUDI_STAGE8_DOMAIN_ALL | (UINT32_C(1) << 7));
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_DOMAIN);
    CHECK(yudi_stage8_gate_armed(&gate) == 0u);

    /* One explicit grant covers exactly the requested bits. */
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU | YUDI_STAGE8_DOMAIN_CP);
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_OK);
    CHECK(yudi_stage8_gate_armed(&gate) == 1u);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_SMMU) == 1);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_CP) == 1);
    CHECK(yudi_stage8_gate_domain(&gate,
                                  YUDI_STAGE8_DOMAIN_SMMU | YUDI_STAGE8_DOMAIN_CP)
          == 1);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_ZAP) == 0);
    CHECK(yudi_stage8_gate_domain(&gate,
                                  YUDI_STAGE8_DOMAIN_SMMU | YUDI_STAGE8_DOMAIN_ZAP)
          == 0);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_ALL) == 0);
    CHECK(yudi_stage8_gate_domain(&gate, UINT32_C(1) << 7) == 0);

    /* A grant cannot be widened and cannot be laundered by re-authorizing. */
    auth = make_auth(YUDI_STAGE8_DOMAIN_ALL);
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_STATE);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_ZAP) == 0);

    /* Revocation is terminal for this gate object. */
    CHECK(yudi_stage8_gate_revoke(&gate) == YUDI_STAGE8_OK);
    CHECK(yudi_stage8_gate_armed(&gate) == 0u);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_SMMU) == 0);
    auth = make_auth(YUDI_STAGE8_DOMAIN_SMMU);
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_STATE);
    /* Re-initializing the same object must not resurrect a revoked gate. */
    yudi_stage8_gate_init(&gate);
    CHECK(yudi_stage8_gate_armed(&gate) == 0u);
    CHECK(yudi_stage8_gate_domain(&gate, YUDI_STAGE8_DOMAIN_SMMU) == 0);
    CHECK(yudi_stage8_gate_authorize(&gate, &auth) == YUDI_STAGE8_ERR_STATE);
    CHECK(yudi_stage8_gate_revoke(NULL) == YUDI_STAGE8_ERR_INPUT);
    memset(&gate, 0, sizeof(gate));
    CHECK(yudi_stage8_gate_revoke(&gate) == YUDI_STAGE8_ERR_STATE);

    printf("PASS: stage8 authorization gate\n");
    return 0;
}
