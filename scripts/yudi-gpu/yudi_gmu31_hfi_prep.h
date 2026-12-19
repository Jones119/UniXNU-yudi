/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* GMU31 stage32 HFI queue preparation contract (host-testable).
 *
 * This is the platform-side half of the S2 HFI contract: it decides whether
 * the firmware name, the table IOVA/extent and the caller-owned table snapshot
 * may be handed to the stage32 path. It does not build the table, write a queue
 * or touch memory; all values come from the caller, and the layout is checked
 * by yudi_hfi_contract_table() rather than duplicated here.
 *
 * Fail-closed rules:
 *   - stage must be 32 (stage31 is release + FW_INIT only);
 *   - the firmware name must be exactly "gmu_gen70000.bin";
 *   - the table IOVA must be 4 KiB aligned, 32-bit and cover the table;
 *   - the extent must cover 840 B + three 4 KiB queues and fit 32 bits;
 *   - the table layout must pass the S2 contract validator;
 *   - every queue must be empty (read_index == write_index).
 */
#ifndef YUDI_GMU31_HFI_PREP_H
#define YUDI_GMU31_HFI_PREP_H

#include <stdint.h>

#include "yudi_hfi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GMU31_HFI_PREP_VERSION 1u
#define YUDI_GMU31_HFI_PREP_MAX_FIRMWARE 64u
#define YUDI_GMU31_HFI_PREP_FIRMWARE "gmu_gen70000.bin"

enum {
    YUDI_GMU31_HFI_PREP_OK = 0,
    YUDI_GMU31_HFI_PREP_ERR_INPUT = -1,
    /* Missing, oversized or not the recorded gen7 GMU firmware name. */
    YUDI_GMU31_HFI_PREP_ERR_FIRMWARE = -2,
    /* Table IOVA is zero, unaligned, or does not cover the HFI block. */
    YUDI_GMU31_HFI_PREP_ERR_IOVA = -3,
    /* Extent is too small or wraps past 4 GiB. */
    YUDI_GMU31_HFI_PREP_ERR_EXTENT = -4,
    /* yudi_hfi_contract_table() rejected the snapshot. */
    YUDI_GMU31_HFI_PREP_ERR_TABLE = -5,
    /* A queue already holds data; preparation must start from empty rings. */
    YUDI_GMU31_HFI_PREP_ERR_QUEUE_BUSY = -6,
    /* The caller is not on the stage32 path. */
    YUDI_GMU31_HFI_PREP_ERR_STAGE = -7
};

typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t stage;
    uint32_t table_iova;
    uint32_t extent_bytes;
    uint32_t firmware_len;
    char firmware[YUDI_GMU31_HFI_PREP_MAX_FIRMWARE];
    const YudiHfiTable *table;
} YudiGmu31HfiPrepInput;

/* Derived queue geometry. Queue start addresses and indices are copied from
 * the validated snapshot; nothing here is invented. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    int error;
    uint32_t table_iova;
    uint32_t extent_bytes;
    uint32_t queue_count;
    uint32_t queue_iova[YUDI_HFI_QUEUE_COUNT];
    uint32_t queue_bytes;
    uint32_t read_index[YUDI_HFI_QUEUE_COUNT];
    uint32_t write_index[YUDI_HFI_QUEUE_COUNT];
    uint32_t firmware_len;
    uint8_t prepared;
    uint8_t reserved[3];
} YudiGmu31HfiPrepStatus;

/* Validates the preparation input. The status is always written; the return
 * value repeats status->error. No queue or MMIO access. */
int yudi_gmu31_hfi_prep(const YudiGmu31HfiPrepInput *input,
                        YudiGmu31HfiPrepStatus *out_status);

const char *yudi_gmu31_hfi_prep_error_name(int error);

#ifdef __cplusplus
}
#endif
#endif
