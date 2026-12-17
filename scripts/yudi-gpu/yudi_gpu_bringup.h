/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host-only CP/SMMU/ZAP bring-up ordering and retention state machine.
 *
 * Behavioral reference: nagatoquin33/UniXNU-diting commit
 * 8451e9de61c5eb6144bcb888609bff5a5efc34d6 (DitingAdrenoCp.cpp,
 * DitingAdrenoZap.c, DitingAdrenoSmmu.c).  This module is an independent yudi
 * implementation: it copies no source, comments or tests, embeds no diting
 * stream slots, physical addresses, opcodes or firmware paths, and performs no
 * MMIO or device call.
 *
 * The caller supplies every board-specific value in YudiGpuBringupConfig and
 * supplies the result of each bring-up action in YudiGpuBringupEvidence.  The
 * machine enforces the reviewed order:
 *
 *   SMMU -> GBIF -> CP_ME_INIT -> ZAP -> SECURE_MODE -> FENCE
 *
 * and records the state transition.  An accepted step retains resources; an
 * evidence failure poisons and retains the lifecycle and refuses every later
 * step.  A refused argument, order or duplicate call leaves the existing
 * evidence untouched.  The ZAP step also has a prerequisite distinct from
 * evidence failure: zap_platform_ready == 0 returns PREREQ before the attempt
 * starts and leaves the lifecycle unpoisoned, uncounted and resumable at ZAP.
 * Only the reset owner, presenting the generation this module issued for the
 * object address, may clear the lifecycle.
 *
 * Lifecycle: an initialized object occupies a slot in the module live table.
 * memset() zeroes the struct but not the slot, so a wiped address is refused
 * as a new lifecycle until the reset owner releases the issued generation.
 * The live table and lifecycle counter are static and have no internal lock.
 * All calls are therefore non-reentrant and require external serialization by
 * the single owner that drives the bring-up; concurrent calls are outside the
 * contract.  Reset clears this object only; it does not release BOs, ring
 * state, CP state, SMMU contexts or ZAP memory, which remain their owners' duty.
 */
#ifndef YUDI_GPU_BRINGUP_H
#define YUDI_GPU_BRINGUP_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GPU_BRINGUP_MAGIC UINT32_C(0x59424750) /* "YBGP" */
#define YUDI_GPU_BRINGUP_MAX_STREAMS 4u
/* Upper bounds for the SMMU geometry inputs.  They match the yudi SMMU
 * audit arrays (24 SMR groups, 32 context-bank scan slots); the FDT declares
 * 24 SMRs and 21 context banks, while a caller may configure the observed
 * in-range counts. */
#define YUDI_GPU_BRINGUP_MAX_SMR 24u
#define YUDI_GPU_BRINGUP_MAX_CB 32u

typedef enum {
    YUDI_GPU_BRINGUP_STEP_SMMU = 0,
    YUDI_GPU_BRINGUP_STEP_GBIF,
    YUDI_GPU_BRINGUP_STEP_CP_ME_INIT,
    YUDI_GPU_BRINGUP_STEP_ZAP,
    YUDI_GPU_BRINGUP_STEP_SECURE_MODE,
    YUDI_GPU_BRINGUP_STEP_FENCE,
    YUDI_GPU_BRINGUP_STEP_COUNT
} YudiGpuBringupStep;

enum {
    YUDI_GPU_BRINGUP_OK = 0,
    YUDI_GPU_BRINGUP_INVALID = -1,
    YUDI_GPU_BRINGUP_STATE = -2,
    /* The step evidence was rejected; the object is now poisoned/retained. */
    YUDI_GPU_BRINGUP_FAILED = -3,
    /* The ZAP platform_ready precondition is not satisfied yet.  No attempt is
     * counted, the lifecycle is not poisoned or newly retained, and the caller
     * may retry ZAP with the same state once the platform is ready. */
    YUDI_GPU_BRINGUP_PREREQ = -4
};

typedef struct {
    uint32_t sid;
    uint32_t mask;
    uint32_t slot;
} YudiGpuBringupStream;

/* Observed per-stream binding in config.streams[] order.  bound must be
 * nonzero; sid/mask/slot must match the configured stream entry. */
typedef struct {
    uint32_t sid;
    uint32_t mask;
    uint32_t slot;
    unsigned bound;
} YudiGpuBringupStreamBinding;

/* Caller-owned yudi inputs.  Zero-initialize and fill from the board profile;
 * this module supplies no defaults.  Firmware paths are deliberately absent:
 * the machine consumes only addresses, sizes and capabilities. */
typedef struct {
    YudiGpuBringupStream streams[YUDI_GPU_BRINGUP_MAX_STREAMS];
    unsigned stream_count;
    unsigned sid_bits;
    unsigned smr_count;
    unsigned cb_count;
    unsigned bank;
    unsigned asid;
    uint32_t actlr;
    uint64_t sqe_iova;
    uint64_t pwrup_iova;
    uint64_t ring_iova;
    uint64_t fence_iova;
    uint32_t fence_word_offset;
    uint32_t fence_bytes;
    uint64_t scratch_iova;
    uint32_t scratch_value;
    uint32_t me_init_mask;
    uint32_t hardware_contexts;
    uint32_t rbbm_busy_mask;
    uint32_t secure_mode_opcode;
    unsigned zap_pas_id;
    uint64_t zap_metadata_phys;
    uint32_t zap_metadata_bytes;
    uint64_t zap_reserved_phys;
    uint32_t zap_reserved_bytes;
    uint32_t zap_image_span;
} YudiGpuBringupConfig;

/* Observations collected by the caller's platform layer.  Only fields for the
 * requested step are read; zero-initialize the struct before filling them. */
typedef struct {
    /* SMMU domain: SCTLR readback must be zero (context disabled), ACTLR
     * immediate/delayed readback, fault status, observed geometry/bank/ASID
     * and the attached/bound streams from config.streams[]. */
    uint32_t sctlr;
    uint32_t actlr_readback;
    uint32_t actlr_delayed;
    uint32_t fsr;
    unsigned smr_count_seen;
    unsigned cb_count_seen;
    unsigned bank_seen;
    unsigned asid_seen;
    unsigned attached_streams;
    unsigned binding_count;
    YudiGpuBringupStreamBinding bindings[YUDI_GPU_BRINGUP_MAX_STREAMS];

    /* GBIF release: both halt words must read zero.  ACK values are recorded
     * by the caller but are not a release prerequisite. */
    uint32_t gbif_halt;
    uint32_t rbbm_gbif_halt;
    uint32_t gbif_halt_ack;
    uint32_t rbbm_gbif_halt_ack;

    /* CP bootstrap: SQE/power-up/ME_INIT inputs and drain state. */
    uint64_t sqe_iova_seen;
    uint64_t pwrup_iova_seen;
    uint64_t ring_iova_seen;
    uint32_t me_init_mask_seen;
    uint32_t hardware_contexts_seen;
    uint32_t rptr;
    uint32_t wptr;
    uint32_t rbbm_status;
    unsigned faulted;

    /* ZAP/PAS: 0 is success; transport and secure result are signed x0/x1. */
    int zap_result;
    int32_t zap_transport;
    int64_t zap_secure_result;
    unsigned zap_platform_ready;
    unsigned zap_pas_id_seen;
    uint64_t zap_metadata_phys_seen;
    uint64_t zap_reserved_phys_seen;
    uint32_t zap_image_span_seen;

    /* Post-ZAP secure transition drain. */
    uint32_t secure_mode_opcode_seen;
    uint32_t secure_rptr;
    uint32_t secure_wptr;
    uint32_t secure_rbbm_status;
    unsigned secure_faulted;

    /* Real fence: CP-written scratch value plus timestamp fence observation.
     * Observed fence dword offset/byte span must match config.fence_*; idle-only
     * observation is never accepted as the first real fence. */
    uint64_t fence_iova_seen;
    uint64_t scratch_iova_seen;
    uint32_t fence_word_offset_seen;
    uint32_t fence_bytes_seen;
    uint32_t fence_target;
    uint32_t fence_observed;
    uint32_t scratch_expected;
    uint32_t scratch_observed;
    unsigned fence_faulted;
    unsigned fence_used_idle_only;
} YudiGpuBringupEvidence;

typedef struct {
    uint32_t magic;
    uint32_t generation;
    unsigned initialized;
    unsigned poisoned;
    unsigned retained;
    unsigned done;
    unsigned completed_mask;
    unsigned next_step;
    unsigned failed_step;
    unsigned failures;
    unsigned zap_attempts;
    unsigned fence_attempts;
    YudiGpuBringupConfig config;
} YudiGpuBringup;

/* Validate config and start one lifecycle.  A non-fresh object, a live address
 * or a config with non-canonical/overlapping SIDs, out-of-range SMR/CB counts,
 * overlapping/aligned-out 48-bit IOVA regions, invalid ZAP geometries or bad
 * address/alignment is refused without touching the object. */
int yudi_gpu_bringup_init(YudiGpuBringup *bringup,
                          const YudiGpuBringupConfig *config);

/* Execute the next required step.  Out-of-order, duplicate or post-poison
 * calls return STATE and preserve all evidence.  Rejected evidence returns
 * FAILED and leaves the object poisoned/retained; only reset clears it.  A ZAP
 * call with zap_platform_ready == 0 returns PREREQ and changes nothing, so it
 * can be retried; it is not an attempted ZAP and never poisons. */
int yudi_gpu_bringup_step(YudiGpuBringup *bringup, YudiGpuBringupStep step,
                          const YudiGpuBringupEvidence *evidence);

/* Read-only lifecycle identity; zero for a fresh or wiped object. */
uint32_t yudi_gpu_bringup_generation(const YudiGpuBringup *bringup);

/* Nonzero only while the object carries the generation issued for its address. */
int yudi_gpu_bringup_live(const YudiGpuBringup *bringup);

/* Nonzero only for a live, completed, non-poisoned lifecycle. */
int yudi_gpu_bringup_ready(const YudiGpuBringup *bringup);

/* Reset-owner cleanup: generation must match the issued value for the address.
 * Performs no hardware action; zeroes the object and frees the live slot. */
int yudi_gpu_bringup_reset(YudiGpuBringup *bringup, uint32_t generation);

#ifdef __cplusplus
}
#endif
#endif
