/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 9 Turnip interoperability contract: profile and version handshake only.
 *
 * This module does not load Turnip, Mesa, libvulkan or a Vulkan ICD, does not
 * create a VkInstance/VkDevice and does not call the metal2vulkan bridge. It
 * compares a caller-supplied profile with the yudi A730v3 values and records
 * whether a caller-supplied probe reported a driver. Both the chip id and the
 * FD725/GMEM values are the 21H461 plan profile; GMEM and FD725 were never
 * read back from the target, so `verified` and `gmem_verified` stay 0 even
 * after a successful contract handshake.
 */
#ifndef YUDI_TURNIP_ABI_H
#define YUDI_TURNIP_ABI_H

#include <stdint.h>

#include "yudi_stage9_authority.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_TURNIP_HANDSHAKE_MAGIC UINT32_C(0x59395448) /* "Y9TH" */
#define YUDI_TURNIP_HANDSHAKE_VERSION 1u
#define YUDI_TURNIP_BACKEND_MAGIC UINT32_C(0x59395442) /* "Y9TB" */
#define YUDI_TURNIP_BACKEND_VERSION 1u

#define YUDI_TURNIP_CHIP_ID UINT32_C(0x07030002)
#define YUDI_TURNIP_FD_DEVICE_ID 725u
#define YUDI_TURNIP_GMEM_BYTES (UINT64_C(2) * 1024u * 1024u)
#define YUDI_TURNIP_BO_ALIGNMENT 4096u
#define YUDI_TURNIP_SERVICE_NAME "IOAcceleratorES"
/* FNV-1a 64 of YUDI_TURNIP_SERVICE_NAME. */
#define YUDI_TURNIP_SERVICE_HASH UINT64_C(0xcd9783d039669574)

enum {
    YUDI_TURNIP_OK = 0,
    YUDI_TURNIP_ERR_INPUT = -550,
    YUDI_TURNIP_ERR_AUTH = -551,
    YUDI_TURNIP_ERR_VERSION = -552,
    YUDI_TURNIP_ERR_CHIP = -553,
    YUDI_TURNIP_ERR_PROFILE = -554,
    YUDI_TURNIP_ERR_ALIGNMENT = -555,
    YUDI_TURNIP_ERR_STATE = -556,
    YUDI_TURNIP_ERR_NOT_RUN = -557,
    YUDI_TURNIP_ERR_ABI = -558,
    YUDI_TURNIP_ERR_DRIVER = -559
};

enum {
    /* A recorded terminal result for this handshake object: the probe reported
     * no driver. It is not a retryable/in-progress state. Re-probing requires
     * a fresh zero-initialized handshake object after the driver state changes;
     * calling handshake again on the same stamped object returns STATE. */
    YUDI_TURNIP_STATE_NOT_RUN = 0,
    YUDI_TURNIP_STATE_READY = 1,
    YUDI_TURNIP_STATE_FAILED = 2
};

/* api_version uses the Vulkan VK_MAKE_VERSION layout. min_api_version is the
 * caller's contract floor; this module accepts only a 1.x runtime at or above
 * that floor and refuses to invent a minor version. */
typedef struct {
    uint32_t struct_size;
    uint32_t version;
    uint32_t api_version;
    uint32_t min_api_version;
    uint32_t chip_id;
    uint32_t fd_dev_id;
    uint64_t gmem_bytes;
    uint32_t bo_alignment;
    uint32_t reserved;
    uint64_t driver_build;
    uint64_t service_name_hash;
} YudiTurnipProfile;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t state;
    /* Always 0: a profile match is not a hardware or driver verification. */
    uint32_t verified;
    /* Always 0: GMEM was not read back from this target. */
    uint32_t gmem_verified;
    uint32_t reserved;
    YudiTurnipProfile profile;
} YudiTurnipHandshake;

/* Caller-supplied probe. driver_probe returns 0 only when a real Turnip
 * driver is present; handshake receives the already validated profile.
 *
 * Lifetime: the backend and its cookie are caller-owned and must stay valid
 * for the duration of yudi_turnip_handshake(); the handshake copies only the
 * validated profile, not the backend pointer. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint32_t reserved;
    void *cookie;
    int (*driver_probe)(void *cookie);
    int (*handshake)(void *cookie, const YudiTurnipProfile *profile);
} YudiTurnipBackend;

_Static_assert(sizeof(YudiTurnipProfile) == 56u, "turnip profile size");
_Static_assert(sizeof(YudiTurnipHandshake) == 80u, "turnip handshake size");

/* Fills the fixed yudi A730v3 expectations and leaves api_version,
 * min_api_version and driver_build for the caller. */
void yudi_turnip_profile_defaults(YudiTurnipProfile *profile);

/* Validates the profile without calling any backend. */
int yudi_turnip_version_check(const YudiTurnipProfile *profile);

/* Requires YUDI_STAGE9_DOMAIN_TURNIP, a complete backend and driver_probe
 * returning 0. Without those it reports NOT_RUN/FAILED and never claims a
 * ready driver. A stamped handshake object is terminal. The gate is
 * caller-owned and must outlive this call. */
int yudi_turnip_handshake(YudiTurnipHandshake *handshake,
                          const YudiTurnipProfile *profile,
                          const YudiTurnipBackend *backend,
                          const YudiGpuStage9Gate *gate);

uint32_t yudi_turnip_state(const YudiTurnipHandshake *handshake);

#ifdef __cplusplus
}
#endif
#endif
