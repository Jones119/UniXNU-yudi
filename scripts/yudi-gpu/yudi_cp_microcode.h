/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 8 CP microcode / SQE queue / real-fence contract.
 *
 * Gap this module fills: yudi_a730_cp.c already submits CP_THREAD_CONTROL and
 * CP_ME_INIT through yudi_gpu_ring.c, and yudi_fence.c already observes a
 * CP-written timestamp. What was missing is the layer before that:
 *
 *   - the SQE microcode image (skip 4-byte header, digest it, upload it to the
 *     GPU-visible IOVA CP_SQE_INSTR_BASE points at),
 *   - one SQE/ring descriptor that ties the microcode, ring, read-pointer
 *     shadow, fence dword and scratch dword together and proves they do not
 *     alias,
 *   - the rule that a completed timestamp alone is not a finished bring-up:
 *     the CP must also have written the scratch value, and an idle-only
 *     observation is never accepted as the first real fence.
 *
 * Nothing here is enabled by default. upload() refuses with AUTHORITY unless
 * YUDI_STAGE8_DOMAIN_CP is granted through yudi_stage8_authority.h; verify() and
 * the pure plan/fence checks touch no device. No MMIO, register offset,
 * firmware path or board address is embedded: the caller supplies the image,
 * its IOVA and every geometry value.
 */
#ifndef YUDI_CP_MICROCODE_H
#define YUDI_CP_MICROCODE_H

#include <stdint.h>

#include "yudi_gpu_ring.h"
#include "yudi_stage8_authority.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_CP_MICROCODE_MAGIC UINT32_C(0x59434d43) /* "YCMC" */
#define YUDI_CP_DIGEST_BYTES 32u
#define YUDI_CP_MIN_RING_DWORDS 2048u
#define YUDI_CP_MAX_RING_DWORDS 262144u
#define YUDI_CP_MIN_BLOCK_DWORDS 8u
#define YUDI_CP_MAX_BLOCK_DWORDS 512u
#define YUDI_CP_LIMIT (UINT64_C(1) << 48)

enum {
    YUDI_CP_OK = 0,
    YUDI_CP_ERR_INPUT = -440,
    /* Missing/unknown geometry: digest callback, queue field or span. */
    YUDI_CP_ERR_GEOMETRY = -441,
    /* Ring/BO/SQE descriptor disagreement or aliasing region. */
    YUDI_CP_ERR_QUEUE = -442,
    /* Not authorized: no callback ran. */
    YUDI_CP_ERR_AUTHORITY = -443,
    YUDI_CP_ERR_STATE = -444,
    YUDI_CP_ERR_IO = -445,
    /* Microcode digest mismatch before any device write. */
    YUDI_CP_ERR_VERIFY = -446,
    /* Fence evidence rejected. */
    YUDI_CP_ERR_FENCE = -447,
    YUDI_CP_ERR_FAULT = -448,
    YUDI_CP_ERR_RETAINED = -449
};

typedef struct {
    const uint8_t *bytes; /* full file image, caller-owned */
    uint32_t bytes_len;
    uint32_t header_bytes; /* 0, or 4 for the SQE file header */
    uint64_t iova;         /* also the CP_SQE_INSTR_BASE value */
    uint8_t digest[YUDI_CP_DIGEST_BYTES]; /* expected digest of the payload */
} YudiCpMicrocodeImage;

typedef struct {
    uint64_t sqe_instr_base;
    uint64_t ring_iova;
    uint32_t ring_dwords;
    uint32_t block_dwords;
    uint64_t shadow_iova;
    uint32_t shadow_bytes;
    uint64_t fence_iova;
    uint32_t fence_word_offset;
    uint32_t fence_bytes;
    uint64_t scratch_iova;
    uint32_t scratch_bytes;
    uint32_t scratch_value;
    uint32_t me_init_mask;
    uint32_t hardware_contexts;
} YudiCpSqeQueue;

typedef struct {
    uint64_t payload_bytes;
    uint64_t payload_dwords;
    uint32_t ring_bytes;
    uint32_t regions; /* described regions (5); shadow may sit in the fence page */
} YudiCpSqePlan;

typedef struct {
    void *cookie;
    /* Compute the 32-byte digest of the payload (header skipped). */
    int (*digest)(void *cookie, const uint8_t *bytes, uint32_t len,
                  uint8_t out[YUDI_CP_DIGEST_BYTES]);
    /* Make the payload GPU-visible at iova. */
    int (*upload)(void *cookie, uint64_t iova, const uint8_t *bytes,
                  uint32_t len);
} YudiCpMicrocodeOps;

enum {
    YUDI_CP_STATE_FRESH = 0,
    YUDI_CP_STATE_PLANNED = 1,
    YUDI_CP_STATE_VERIFIED = 2,
    YUDI_CP_STATE_UPLOADED = 3
};

typedef struct {
    uint32_t magic;
    uint32_t generation;
    uint32_t state;
    uint32_t poisoned;
    uint32_t retained;
    uint32_t verified;
    uint32_t uploaded;
    uint32_t failures;
    YudiGpuStage8Gate *gate;
    YudiCpSqePlan plan;
    uint8_t digest[YUDI_CP_DIGEST_BYTES];
    /* Identity of the payload verify() accepted. upload() recomputes the
     * digest of its own buffer and requires the same IOVA and byte count, so a
     * different (or relocated) payload cannot ride on a previous verify. */
    uint64_t verified_iova;
    uint64_t verified_payload;
} YudiCpMicrocode;

/* Fence evidence as observed by the platform after a submission. */
typedef struct {
    uint64_t fence_iova_seen;
    uint64_t scratch_iova_seen;
    uint32_t fence_word_offset_seen;
    uint32_t fence_bytes_seen;
    uint32_t fence_target;
    uint32_t fence_observed;
    uint32_t scratch_expected;
    uint32_t scratch_observed;
    unsigned fence_faulted;
    /* Set when the caller only proved RPTR==WPTR: never a real fence. */
    unsigned idle_only;
} YudiCpFenceEvidence;

typedef struct {
    uint32_t target;
    uint32_t observed;
    uint32_t scratch;
    uint64_t fence_iova;
} YudiCpFenceResult;

/* Validate the image/queue geometry and the non-aliasing layout. Pure: no I/O,
 * no state. Every numeric field is required; nothing is defaulted. */
int yudi_cp_microcode_plan(const YudiCpMicrocodeImage *image,
                           const YudiCpSqeQueue *queue, YudiCpSqePlan *plan);

/* Cross-check the descriptor against the already programmed ring/BO lifecycle.
 * The ring must be live, programmed and both BOs mapped at the queued IOVAs:
 * this reuses yudi_gpu_ring/yudi_gpu_bo evidence instead of re-deriving it. */
int yudi_cp_queue_check(const YudiCpSqeQueue *queue, const YudiGpuRing *ring);

/* Zero-initialize, stamp magic and take one lifecycle generation. */
int yudi_cp_microcode_init(YudiCpMicrocode *mc, YudiGpuStage8Gate *gate);

/* Hash the payload and compare it with image->digest before any device write.
 * A mismatch is a clean rejection: no poison, no state change. */
int yudi_cp_microcode_verify(YudiCpMicrocode *mc,
                             const YudiCpMicrocodeImage *image,
                             const YudiCpSqePlan *plan,
                             const YudiCpMicrocodeOps *ops);

/* Upload the verified payload under CP authority. Any failure after the first
 * upload callback poisons and retains; there is no retry. */
int yudi_cp_microcode_upload(YudiCpMicrocode *mc,
                             const YudiCpMicrocodeImage *image,
                             const YudiCpSqePlan *plan,
                             const YudiCpMicrocodeOps *ops);

/* Reset-owner release. Requires the issued generation; a poisoned/retained
 * object is refused so the BO/IOVA ownership stays with the reset owner. */
int yudi_cp_microcode_release(YudiCpMicrocode *mc, uint32_t generation);

/* Pure real-fence check: target reached, scratch written with the configured
 * value, addresses/offsets matching the queue, no fault and no idle-only
 * proof. Returns FENCE/FAULT/INPUT; it never wakes a waiter and never writes. */
int yudi_cp_fence_confirm(const YudiCpFenceEvidence *evidence,
                          const YudiCpSqeQueue *queue,
                          YudiCpFenceResult *out);

/* Read-only lifecycle identity; zero for a fresh or wiped object. */
uint32_t yudi_cp_microcode_generation(const YudiCpMicrocode *mc);

#ifdef __cplusplus
}
#endif
#endif
