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

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_ZAP_VERSION 1u
#define YUDI_ZAP_MAGIC 0x5a415031u /* "ZAP1" */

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

#ifdef __cplusplus
}
#endif
#endif
