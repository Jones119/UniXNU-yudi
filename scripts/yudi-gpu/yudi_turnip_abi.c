/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_turnip_abi.h"

static void turnip_zero(void *destination, unsigned bytes)
{
    uint8_t *p = (uint8_t *)destination;
    for (unsigned i = 0; i < bytes; ++i) p[i] = 0;
}

static uint32_t turnip_api_major(uint32_t version)
{
    return (version >> 22) & 0x1ffu;
}

void yudi_turnip_profile_defaults(YudiTurnipProfile *profile)
{
    if (!profile) return;
    turnip_zero(profile, (unsigned)sizeof(*profile));
    profile->struct_size = (uint32_t)sizeof(*profile);
    profile->version = YUDI_TURNIP_HANDSHAKE_VERSION;
    profile->chip_id = YUDI_TURNIP_CHIP_ID;
    profile->fd_dev_id = YUDI_TURNIP_FD_DEVICE_ID;
    profile->gmem_bytes = YUDI_TURNIP_GMEM_BYTES;
    profile->bo_alignment = YUDI_TURNIP_BO_ALIGNMENT;
    profile->service_name_hash = YUDI_TURNIP_SERVICE_HASH;
}

int yudi_turnip_version_check(const YudiTurnipProfile *profile)
{
    if (!profile) return YUDI_TURNIP_ERR_INPUT;
    if (profile->struct_size != (uint32_t)sizeof(*profile) ||
        profile->version != YUDI_TURNIP_HANDSHAKE_VERSION ||
        profile->reserved != 0u)
        return YUDI_TURNIP_ERR_VERSION;
    if (profile->api_version == 0u || profile->min_api_version == 0u ||
        profile->api_version < profile->min_api_version ||
        turnip_api_major(profile->api_version) != 1u)
        return YUDI_TURNIP_ERR_VERSION;
    if (profile->chip_id != YUDI_TURNIP_CHIP_ID)
        return YUDI_TURNIP_ERR_CHIP;
    if (profile->fd_dev_id != YUDI_TURNIP_FD_DEVICE_ID ||
        profile->gmem_bytes != YUDI_TURNIP_GMEM_BYTES)
        return YUDI_TURNIP_ERR_PROFILE;
    if (profile->bo_alignment != YUDI_TURNIP_BO_ALIGNMENT)
        return YUDI_TURNIP_ERR_ALIGNMENT;
    if (profile->driver_build == 0u ||
        profile->service_name_hash != YUDI_TURNIP_SERVICE_HASH)
        return YUDI_TURNIP_ERR_VERSION;
    return YUDI_TURNIP_OK;
}

static int turnip_backend_check(const YudiTurnipBackend *backend)
{
    if (!backend) return YUDI_TURNIP_ERR_ABI;
    if (backend->magic != YUDI_TURNIP_BACKEND_MAGIC ||
        backend->version != YUDI_TURNIP_BACKEND_VERSION ||
        backend->struct_size != (uint32_t)sizeof(*backend) ||
        backend->reserved != 0u)
        return YUDI_TURNIP_ERR_ABI;
    if (!backend->driver_probe || !backend->handshake)
        return YUDI_TURNIP_ERR_ABI;
    return YUDI_TURNIP_OK;
}

int yudi_turnip_handshake(YudiTurnipHandshake *handshake,
                          const YudiTurnipProfile *profile,
                          const YudiTurnipBackend *backend,
                          const YudiGpuStage9Gate *gate)
{
    int status;
    if (!handshake || !profile || !gate) return YUDI_TURNIP_ERR_INPUT;
    if (!yudi_stage9_gate_domain(gate, YUDI_STAGE9_DOMAIN_TURNIP))
        return YUDI_TURNIP_ERR_AUTH;
    status = yudi_turnip_version_check(profile);
    if (status != YUDI_TURNIP_OK) return status;
    status = turnip_backend_check(backend);
    if (status != YUDI_TURNIP_OK) return status;
    if (handshake->magic == YUDI_TURNIP_HANDSHAKE_MAGIC)
        return YUDI_TURNIP_ERR_STATE;
    if (backend->driver_probe(backend->cookie) != 0) {
        turnip_zero(handshake, (unsigned)sizeof(*handshake));
        handshake->magic = YUDI_TURNIP_HANDSHAKE_MAGIC;
        handshake->version = YUDI_TURNIP_HANDSHAKE_VERSION;
        handshake->state = YUDI_TURNIP_STATE_NOT_RUN;
        handshake->profile = *profile;
        return YUDI_TURNIP_ERR_NOT_RUN;
    }
    if (backend->handshake(backend->cookie, profile) != 0) {
        turnip_zero(handshake, (unsigned)sizeof(*handshake));
        handshake->magic = YUDI_TURNIP_HANDSHAKE_MAGIC;
        handshake->version = YUDI_TURNIP_HANDSHAKE_VERSION;
        handshake->state = YUDI_TURNIP_STATE_FAILED;
        handshake->profile = *profile;
        return YUDI_TURNIP_ERR_DRIVER;
    }
    turnip_zero(handshake, (unsigned)sizeof(*handshake));
    handshake->magic = YUDI_TURNIP_HANDSHAKE_MAGIC;
    handshake->version = YUDI_TURNIP_HANDSHAKE_VERSION;
    handshake->state = YUDI_TURNIP_STATE_READY;
    /* Contract-only readiness: never hardware or driver-version evidence. */
    handshake->verified = 0u;
    handshake->gmem_verified = 0u;
    handshake->profile = *profile;
    return YUDI_TURNIP_OK;
}

uint32_t yudi_turnip_state(const YudiTurnipHandshake *handshake)
{
    if (!handshake || handshake->magic != YUDI_TURNIP_HANDSHAKE_MAGIC ||
        handshake->version != YUDI_TURNIP_HANDSHAKE_VERSION)
        return YUDI_TURNIP_STATE_NOT_RUN;
    return handshake->state;
}
