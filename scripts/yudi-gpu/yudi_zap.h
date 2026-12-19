/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only ZAP (PAS13) metadata/ELF plan and execute contract.
 *
 * Validates an ELF32 little-endian MDT (single PT_LOAD code segment), physical
 * metadata/reserved layout and the three SCM PAS call ordering (init image,
 * relocation setup, auth/reset). No SCM call is implemented here; callbacks
 * are platform supplied. Attempted execution is one-shot and any failure
 * poisons/retains the state. No firmware bytes or board addresses live here. */
#ifndef YUDI_ZAP_H
#define YUDI_ZAP_H

#include <stddef.h>
#include <stdint.h>

#include "yudi_stage8_authority.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_ZAP_VERSION 1u
#define YUDI_ZAP_MAGIC 0x5a415031u /* "ZAP1" */
/* GPU PAS id used by the stock Qualcomm ZAP path (kgsl_util.c GPU_PASID=13,
 * recorded in docs/gpu-acceleration-plan.md). It is a documented input, not a
 * substitute for the caller's own reviewed value. */
#define YUDI_ZAP_PAS_GPU 13u

enum {
    YUDI_ZAP_OK = 0,
    YUDI_ZAP_ERR_INPUT = -1,
    YUDI_ZAP_ERR_ELF = -2,
    YUDI_ZAP_ERR_LAYOUT = -3,
    YUDI_ZAP_ERR_PREREQ = -4,
    YUDI_ZAP_ERR_TRANSPORT = -5,
    YUDI_ZAP_ERR_SECURE = -6,
    YUDI_ZAP_ERR_STATE = -7,
    YUDI_ZAP_ERR_RETAINED = -8,
};

typedef struct {
    uint32_t pas_id;
    unsigned platform_ready;
    uint64_t metadata_phys;
    uint32_t metadata_bytes;
    uint64_t reserved_phys;
    uint32_t reserved_bytes;
    uint32_t image_span; /* caller-declared page span, must cover ELF plan */
} YudiZapConfig;

typedef struct {
    uint32_t load_count;
    uint32_t load_offset;
    uint32_t load_filesz;
    uint32_t load_memsz;
    uint32_t load_vaddr;
    uint32_t required_span; /* page-rounded max(vaddr + memsz) */
} YudiZapPlan;

typedef struct {
    void *ctx;
    int (*pas_init_image)(void *ctx, uint64_t metadata_phys,
                          const uint8_t *bytes, uint32_t bytes_len,
                          int32_t *transport_rc, int32_t *secure_result);
    int (*pas_set_reloc)(void *ctx, uint64_t metadata_phys, uint32_t bytes_len,
                         int32_t *transport_rc, int32_t *secure_result);
    int (*pas_auth_reset)(void *ctx, uint32_t pas_id,
                          int32_t *transport_rc, int32_t *secure_result);
} YudiZapOps;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t in_use;
    uint32_t attempted;
    uint32_t poisoned;
    uint32_t retained;
    uint32_t ready;
    uint32_t published;
    uint32_t failures;
    int last_rc;
    int32_t last_transport;
    int32_t last_secure_result;
} YudiZapState;

int yudi_zap_init(YudiZapState *state);

/* Parse ELF32 LE metadata; requires class32/dataLE and exactly one PT_LOAD. */
int yudi_zap_parse_elf(const uint8_t *elf, size_t elf_len, YudiZapPlan *plan);

/* Validate physical layout and that config covers the ELF span. */
int yudi_zap_config_validate(const YudiZapConfig *config,
                             const YudiZapPlan *plan);

/* Validate prerequisites first (platform_ready==0 or invalid layout/ops
 * returns PREREQ/INPUT/LAYOUT without consuming the attempt). After the first
 * SCM callback failure transport/secure result must be zero; any failure after
 * the attempt starts poisons and retains the state permanently. */
int yudi_zap_execute(YudiZapState *state, const YudiZapConfig *config,
                     const YudiZapPlan *plan, const YudiZapOps *ops,
                     const uint8_t *metadata, size_t metadata_len);

/* ---------------------------------------------------------------- firmware
 *
 * ZAP firmware load/verify/release contract. The metadata/SCM plan above only
 * describes the MDT image; the segment bytes still have to be verified and
 * placed in the reserved region. This block owns exactly that step and nothing
 * else: no SCM call, no copy is performed without an explicit
 * YUDI_STAGE8_DOMAIN_ZAP grant, and a missing backend reports NOT_RUN instead
 * of pretending the step happened.
 *
 * Order is verify -> copy -> zero tail. Verification happens before the first
 * device write, so a digest mismatch is a clean rejection (no poison, no
 * retention). Any failure after the copy starts poisons and retains the
 * region: a partially written ZAP image must never be re-authenticated as if
 * it were complete.
 */

#define YUDI_ZAP_FW_MAGIC UINT32_C(0x595a4657) /* "YZFW" */

enum {
    YUDI_ZAP_FW_STATE_FRESH = 0,
    YUDI_ZAP_FW_STATE_PLANNED = 1,
    YUDI_ZAP_FW_STATE_VERIFIED = 2,
    YUDI_ZAP_FW_STATE_LOADED = 3
};

typedef enum {
    YUDI_ZAP_FW_OK = 0,
    YUDI_ZAP_FW_ERR_INPUT = -430,
    YUDI_ZAP_FW_ERR_LAYOUT = -431,
    /* Not authorized: no callback ran. */
    YUDI_ZAP_FW_ERR_AUTH = -432,
    /* Digest mismatch before any device write. */
    YUDI_ZAP_FW_ERR_VERIFY = -433,
    YUDI_ZAP_FW_ERR_STATE = -434,
    YUDI_ZAP_FW_ERR_IO = -435,
    YUDI_ZAP_FW_ERR_RETAINED = -436,
    /* No real SCM/segment backend installed: nothing was attempted. */
    YUDI_ZAP_FW_ERR_NOT_RUN = -437
} YudiZapFwStatus;

/* 1 only when all three SCM transport callbacks are present. */
unsigned yudi_zap_scm_state(const YudiZapOps *ops);
#define YUDI_ZAP_SCM_NOT_RUN 0u
#define YUDI_ZAP_SCM_INSTALLED 1u

typedef struct {
    void *cookie;
    int (*copy_segment)(void *cookie, uint64_t phys, const uint8_t *bytes,
                        uint32_t len);
    /* Zero memsz-filesz bytes at phys; required when the segment has a tail. */
    int (*zero_tail)(void *cookie, uint64_t phys, uint32_t len);
    /* Compare the segment digest with the expected 32 bytes. */
    int (*verify_digest)(void *cookie, const uint8_t *bytes, uint32_t len,
                         const uint8_t expected[32]);
} YudiZapFwOps;

/* 1 only when copy, tail-zero and digest verification are all present. */
unsigned yudi_zap_fw_run_state(const YudiZapFwOps *ops);
#define YUDI_ZAP_FW_NOT_RUN 0u
#define YUDI_ZAP_FW_INSTALLED 1u

typedef struct {
    uint64_t phys;   /* reserved_phys + load_vaddr */
    uint32_t filesz; /* segment bytes copied */
    uint32_t memsz;  /* owned span, filesz + tail */
    uint32_t tail;   /* memsz - filesz, must be zeroed */
} YudiZapFwPlan;

typedef struct {
    uint32_t magic;
    uint32_t generation;
    uint32_t state;
    uint32_t poisoned;
    uint32_t retained;
    uint32_t verified;
    uint32_t loaded;
    uint32_t failures;
    YudiGpuStage8Gate *gate;
    YudiZapFwPlan plan;
    /* Digest of the segment bytes verify() accepted. load() re-derives the
     * digest of its own buffer before the first copy, so a caller cannot swap
     * the payload between verify and load. */
    uint8_t digest[32];
} YudiZapFirmware;

/* Zero-initialize the storage, stamp magic and take one lifecycle generation.
 * A live/memset/used object at a live address is STATE until released. */
int yudi_zap_fw_init(YudiZapFirmware *fw, YudiGpuStage8Gate *gate);

/* Validate that the segment fits the reserved region and the declared image
 * span. Pure; no I/O. */
int yudi_zap_fw_plan(const YudiZapConfig *config, const YudiZapPlan *plan,
                     uint32_t segment_len, YudiZapFwPlan *out);

/* Verify the caller's digest before any device write. Missing backend is
 * NOT_RUN, a mismatch is VERIFY with no state change. */
int yudi_zap_fw_verify(YudiZapFirmware *fw, const YudiZapFwPlan *plan,
                       const uint8_t *segment, uint32_t segment_len,
                       const uint8_t digest[32], const YudiZapFwOps *ops);

/* Copy the verified segment and zero its tail under ZAP authority. Requires a
 * prior successful verify; any failure after the first copy poisons/retains
 * and no retry is accepted. */
int yudi_zap_fw_load(YudiZapFirmware *fw, const YudiZapFwPlan *plan,
                     const uint8_t *segment, uint32_t segment_len,
                     const YudiZapFwOps *ops);

/* Reset-owner release of this lifecycle. Requires the issued generation. A
 * poisoned/retained image is refused: the reserved region belongs to the
 * platform until a full reset proves quiescence. No SCM call is made. */
int yudi_zap_fw_release(YudiZapFirmware *fw, uint32_t generation);

/* Read-only lifecycle identity; zero for a fresh or wiped object. */
uint32_t yudi_zap_fw_generation(const YudiZapFirmware *fw);

#ifdef __cplusplus
}
#endif
#endif
