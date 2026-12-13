/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A730 command-processor start over the abstract ring.
 *
 * Each call resets *cp before doing anything, so done/poisoned/fence/writes
 * never leak from a previous attempt.  This module is not a GPU power, reset
 * or firmware driver.  The caller must already have completed the yudi
 * GMU/HFI path, powered GX/core clocks, released the CP reset, loaded and
 * verified a730_sqe.fw at the real IOVA and hold exclusive MMIO.  The module
 * only writes CP_SQE_INSTR_BASE (or checks it), optionally writes CP_SQE_CNTL
 * and submits CP_THREAD_CONTROL plus CP_ME_INIT through the ring.  The default
 * returns a timestamp fence that proves the CP consumed the words; it does not
 * prove the microcode is healthy.  Setting config.fenced to zero submits the
 * same words without a fence, for first bring-up where event writes are not
 * yet trusted; the caller then proves consumption with yudi_gpu_ring_idle.
 *
 * Because the reset clears poison, retrying after a failed attempt is only
 * safe once the caller has restored the ring and MMIO preconditions; the
 * module cannot verify that on its own.
 *
 * Defaults below are A7XX-family reference values from the pinned Adreno740
 * sources, not yudi hardware evidence.  They are configuration inputs and
 * must be confirmed against yudi's gen7 register table before any device use.
 */
#ifndef YUDI_A730_CP_H
#define YUDI_A730_CP_H

#include <stdint.h>

#include "yudi_gpu_ring.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Reference dword offsets, A7XX family.  See the header comment above. */
#define YUDI_A730_CP_REF_SQE_INSTR_BASE 0x0830u
#define YUDI_A730_CP_REF_SQE_CNTL 0x0808u
#define YUDI_A730_CP_REF_THREAD_CONTROL_OPCODE 0x17u
#define YUDI_A730_CP_REF_ME_INIT_OPCODE 0x48u
#define YUDI_A730_CP_REF_ME_INIT_MASK 0x0000014bu
#define YUDI_A730_CP_REF_HW_CONTEXTS 3u
#define YUDI_A730_CP_REF_ERROR_DETECTION 0x20000000u
#define YUDI_A730_CP_REF_OPERATION_MODE 2u
#define YUDI_A730_CP_REF_CONCURRENT_BIN_DISABLE (UINT32_C(1) << 27)

enum {
    YUDI_A730_CP_OK = 0,
    YUDI_A730_CP_INVALID = -1,
    YUDI_A730_CP_STATE = -2,
    YUDI_A730_CP_IO = -3
};

typedef struct {
    uint32_t sqe_instr_base;   /* 64-bit register dword offset */
    uint32_t sqe_cntl;         /* zero disables the optional write */
    uint32_t sqe_cntl_value;
    uint32_t thread_control_opcode;
    uint32_t me_init_opcode;
    uint32_t me_init_mask;
    uint32_t hardware_contexts;
    uint32_t error_detection;
    uint32_t operation_mode;
    uint32_t concurrent_bin_disable;
    uint64_t sqe_iova;           /* CP_SQE_INSTR_BASE value, 4 KiB aligned */
    uint64_t pwrup_reglist_iova;
    uint32_t sqe_base_programmed;
    /* 1: append a timestamp fence and return it.  0: submit unfenced and let
     * the caller prove consumption with yudi_gpu_ring_idle.  The fenced form
     * is the default; use the unfenced form if event writes are not yet
     * trusted during first bring-up. */
    unsigned fenced;
} YudiA730CpConfig;

typedef struct {
    uint32_t fence;
    uint32_t me_init_mask;
    uint32_t writes;
    unsigned done;
    unsigned poisoned;
} YudiA730Cp;

typedef enum {
    /* The A740 value must never be treated as an A730 fact. */
    YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE = 0,
    /* The abstraction takes this as input; no hardware equivalence claimed. */
    YUDI_A730_DIFF_CONFIGURABLE = 1,
    /* Shared-family expectation that still needs yudi evidence. */
    YUDI_A730_DIFF_UNVERIFIED = 2
} YudiA730DiffPolicy;

typedef struct {
    const char *item;
    const char *a730;
    const char *a740;
    YudiA730DiffPolicy policy;
} YudiA730A740Diff;

/* Fill the reference defaults plus the two caller-owned IOVAs. */
void yudi_a730_cp_config_init(YudiA730CpConfig *config, uint64_t sqe_iova,
                              uint64_t pwrup_iova);

/* Reset *cp, program/verify SQE base, submit CP init and return the timestamp
 * fence.  The ring must already be programmed and the CP must be idle/reset. */
int yudi_a730_cp_init(YudiA730Cp *cp, const YudiGpuRegOps *regs,
                      YudiGpuRing *ring, const YudiA730CpConfig *config,
                      uint32_t *fence);

/* Testable and reviewable A730-vs-A740 difference table. */
const YudiA730A740Diff *yudi_a730_a740_diff(unsigned *count);

#ifdef __cplusplus
}
#endif
#endif
