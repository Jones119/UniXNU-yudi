/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 Turnip profile/version/handshake contract. No driver is loaded. */
#include "yudi_turnip_abi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct {
    int probe_result;
    int handshake_result;
    unsigned probe_calls;
    unsigned handshake_calls;
    YudiTurnipProfile seen;
} Fake;

static int fake_probe(void *cookie)
{
    Fake *fake = cookie;
    ++fake->probe_calls;
    return fake->probe_result;
}

static int fake_handshake(void *cookie, const YudiTurnipProfile *profile)
{
    Fake *fake = cookie;
    ++fake->handshake_calls;
    fake->seen = *profile;
    return fake->handshake_result;
}

static YudiTurnipBackend fake_backend(Fake *fake)
{
    YudiTurnipBackend backend;
    memset(&backend, 0, sizeof(backend));
    backend.magic = YUDI_TURNIP_BACKEND_MAGIC;
    backend.version = YUDI_TURNIP_BACKEND_VERSION;
    backend.struct_size = (uint32_t)sizeof(backend);
    backend.cookie = fake;
    backend.driver_probe = fake_probe;
    backend.handshake = fake_handshake;
    return backend;
}

static YudiGpuStage9Gate armed_gate(uint32_t domains)
{
    YudiGpuStage9Gate gate;
    YudiGpuStage9Auth auth;
    memset(&gate, 0, sizeof(gate));
    yudi_stage9_gate_init(&gate);
    memset(&auth, 0, sizeof(auth));
    auth.magic = YUDI_STAGE9_AUTH_MAGIC;
    auth.version = YUDI_STAGE9_AUTH_VERSION;
    auth.struct_size = YUDI_STAGE9_AUTH_SIZE;
    auth.write_enable = 1u;
    auth.domains = domains;
    auth.token = YUDI_STAGE9_AUTH_TOKEN;
    CHECK(yudi_stage9_gate_authorize(&gate, &auth) == YUDI_STAGE9_OK);
    return gate;
}

static YudiTurnipProfile valid_profile(void)
{
    YudiTurnipProfile profile;
    yudi_turnip_profile_defaults(&profile);
    profile.api_version = (1u << 22) | (1u << 12);
    profile.min_api_version = (1u << 22);
    profile.driver_build = 0x12345678u;
    return profile;
}

static void test_profile_check(void)
{
    YudiTurnipProfile profile = valid_profile();

    CHECK(profile.struct_size == (uint32_t)sizeof(profile));
    CHECK(profile.chip_id == 0x07030002u);
    CHECK(profile.fd_dev_id == 725u);
    CHECK(profile.gmem_bytes == 2u * 1024u * 1024u);
    CHECK(profile.bo_alignment == 4096u);
    CHECK(profile.service_name_hash == YUDI_TURNIP_SERVICE_HASH);
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_OK);

    profile = valid_profile();
    profile.struct_size = 0u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.version = 2u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.reserved = 1u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.api_version = 0u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.min_api_version = 0u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.api_version = (2u << 22);
    profile.min_api_version = (1u << 22);
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.min_api_version = (1u << 22) | (2u << 12);
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.chip_id = 0x07030003u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_CHIP);
    profile = valid_profile();
    profile.fd_dev_id = 730u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_PROFILE);
    profile = valid_profile();
    profile.gmem_bytes = 4u * 1024u * 1024u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_PROFILE);
    profile = valid_profile();
    profile.bo_alignment = 8192u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_ALIGNMENT);
    profile = valid_profile();
    profile.driver_build = 0u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    profile = valid_profile();
    profile.service_name_hash = 0u;
    CHECK(yudi_turnip_version_check(&profile) == YUDI_TURNIP_ERR_VERSION);
    CHECK(yudi_turnip_version_check(NULL) == YUDI_TURNIP_ERR_INPUT);
}

static void test_handshake(void)
{
    YudiTurnipHandshake handshake;
    YudiTurnipProfile profile = valid_profile();
    YudiTurnipBackend backend;
    YudiGpuStage9Gate gate;
    Fake fake;

    memset(&handshake, 0, sizeof(handshake));
    memset(&fake, 0, sizeof(fake));
    backend = fake_backend(&fake);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_NOT_RUN);

    /* No authorization: no probe and no profile leakage. */
    memset(&gate, 0, sizeof(gate));
    yudi_stage9_gate_init(&gate);
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_AUTH);
    CHECK(fake.probe_calls == 0u);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_NOT_RUN);

    gate = armed_gate(YUDI_STAGE9_DOMAIN_METAL);
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_AUTH);
    CHECK(fake.probe_calls == 0u);

    gate = armed_gate(YUDI_STAGE9_DOMAIN_TURNIP);
    CHECK(yudi_turnip_handshake(NULL, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_INPUT);
    CHECK(yudi_turnip_handshake(&handshake, NULL, &backend, &gate) ==
          YUDI_TURNIP_ERR_INPUT);
    CHECK(yudi_turnip_handshake(&handshake, &profile, NULL, &gate) ==
          YUDI_TURNIP_ERR_ABI);
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, NULL) ==
          YUDI_TURNIP_ERR_INPUT);

    backend.magic = 0u;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_ABI);
    backend = fake_backend(&fake);
    backend.struct_size = 0u;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_ABI);
    backend = fake_backend(&fake);
    backend.driver_probe = NULL;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_ABI);
    backend = fake_backend(&fake);
    profile.chip_id = 0u;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_CHIP);
    CHECK(fake.probe_calls == 0u);
    profile = valid_profile();
    CHECK(fake.handshake_calls == 0u);

    /* A probe that reports no driver stays NOT_RUN, not a ready profile. */
    fake.probe_result = 1;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_NOT_RUN);
    CHECK(fake.probe_calls == 1u);
    CHECK(fake.handshake_calls == 0u);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_NOT_RUN);
    CHECK(handshake.verified == 0u);
    CHECK(handshake.gmem_verified == 0u);
    /* NOT_RUN is a recorded terminal result, not a retryable state. */
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_STATE);
    CHECK(fake.probe_calls == 1u);
    memset(&handshake, 0, sizeof(handshake));

    /* A probe-present driver whose handshake fails is FAILED, not READY. */
    fake.probe_result = 0;
    fake.handshake_result = -1;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_DRIVER);
    CHECK(fake.handshake_calls == 1u);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_FAILED);
    CHECK(handshake.verified == 0u);
    memset(&handshake, 0, sizeof(handshake));

    /* Contract handshake success still keeps verified/gmem_verified at 0. */
    fake.handshake_result = 0;
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_OK);
    CHECK(fake.handshake_calls == 2u);
    CHECK(fake.seen.chip_id == YUDI_TURNIP_CHIP_ID);
    CHECK(yudi_turnip_state(&handshake) == YUDI_TURNIP_STATE_READY);
    CHECK(handshake.verified == 0u);
    CHECK(handshake.gmem_verified == 0u);
    CHECK(handshake.profile.api_version == profile.api_version);
    CHECK(yudi_turnip_handshake(&handshake, &profile, &backend, &gate) ==
          YUDI_TURNIP_ERR_STATE);
    CHECK(yudi_turnip_state(NULL) == YUDI_TURNIP_STATE_NOT_RUN);
}

int main(void)
{
    test_profile_check();
    test_handshake();
    printf("PASS: stage9 Turnip ABI/version/handshake contract\n");
    return 0;
}
