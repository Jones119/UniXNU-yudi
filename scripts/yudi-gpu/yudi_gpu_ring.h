/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A7XX-family CP ring and register abstraction.
 *
 * The ring does not own a device or an address space.  It consumes an already
 * programmed register backend plus two mapped BOs: the ring itself and a
 * synthetic fence page whose first dword may be the CP read-pointer shadow and
 * whose configured dword receives the timestamp sequence.  The layout is a
 * host model, not the yudi scratch ABI: pinned gen7 struct adreno_rb_shadow has
 * rptr/bv_rptr/bv_ts at dwords 0/1/2, while RB EOP timestamps live in the
 * separate memstore.  A real backend must pass the actual addresses/offsets.
 * Submission publishes ring memory before advancing CP_RB_WPTR, and every
 * failure after the first ring store poisons the ring because the device may
 * already have observed a partial command stream.
 *
 * Register offsets and packet opcodes live in YudiGpuRingConfig so the A730
 * port can pass values taken from yudi's own gen7 source instead of inheriting
 * the A740 table.
 *
 * Lifecycle: an initialized/programmed object occupies a slot in the module's
 * live table.  A plain memset() zeroes the struct but not the slot, so the
 * address cannot be re-initialized and the lease generation recorded in
 * `generation` cannot be forged by wiping it.  Only an independent reset owner
 * that has quiesced the CP may call yudi_gpu_ring_retire() with the generation
 * it observed; that is the single path that starts a new lifecycle.
 */
#ifndef YUDI_GPU_RING_H
#define YUDI_GPU_RING_H

#include <stdint.h>

#include "yudi_fence.h"
#include "yudi_gpu_bo.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_GPU_RING_MAGIC UINT32_C(0x5947524b) /* "YGRK" */

enum {
    YUDI_GPU_RING_OK = 0,
    YUDI_GPU_RING_INVALID = -1,
    YUDI_GPU_RING_STATE = -2,
    YUDI_GPU_RING_IO = -3,
    YUDI_GPU_RING_CAPACITY = -4,
    YUDI_GPU_RING_TIMEOUT = -5,
    /* ring_bo and fence_bo describe the same or overlapping memory, so
     * programming would zero the ring or its read-pointer shadow. */
    YUDI_GPU_RING_ALIAS = -6,
    /* The operation was refused before any MMIO because the ring cannot prove
     * a consumption source.  Not an I/O error; do not retry it as one and do
     * not treat it as drain. */
    YUDI_GPU_RING_BLOCKED = -7
};

/* Where a read-pointer observation comes from.  A register read is a direct
 * observation; a shadow dword in CPU memory only proves consumption once the
 * platform has a proven device-to-CPU invalidate. */
enum {
    YUDI_GPU_RING_PROOF_NONE = 0,
    YUDI_GPU_RING_PROOF_REGISTER_RPTR = 1,
    YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE = 2
};

#define YUDI_GPU_RING_MIN_BYTES 8192u
#define YUDI_GPU_RING_MAX_BYTES (UINT32_C(1) << 20)
#define YUDI_GPU_RING_DEFAULT_BLOCK_BYTES 32u

/* Abstract MMIO and IRQ interface.  read_reg/write_reg take a dword register
 * index, not a byte address.  irq_wait returns 0 when the mask arrived, a
 * positive value on timeout and a negative value on an access failure. */
typedef struct {
    void *cookie;
    int (*read_reg)(void *cookie, uint32_t reg, uint32_t *value);
    int (*write_reg)(void *cookie, uint32_t reg, uint32_t value);
    int (*irq_wait)(void *cookie, uint32_t irq_mask, uint32_t timeout_us,
                    uint32_t *status);
} YudiGpuRegOps;

typedef struct {
    /* 64-bit registers use the low dword here and the next dword for the
     * high half.  A zero rb_rptr selects the fence-page read-pointer shadow. */
    uint32_t rb_base;
    uint32_t rb_cntl;
    uint32_t rb_rptr_addr;
    uint32_t rb_rptr;
    uint32_t rb_wptr;
    uint32_t rb_scratch;       /* optional; yudi gen7 evidence for 0x885 is
                                * UNKNOWN, leave zero unless separately proven */
    uint32_t ring_bytes;       /* power of two, 8 KiB..1 MiB */
    uint32_t block_bytes;      /* power of two, 32..2048 */
    uint32_t fence_word_offset;/* timestamp dword inside the fence page */
    uint32_t indirect_opcode;  /* CP_INDIRECT_BUFFER */
    uint32_t fence_opcode;     /* CP_EVENT_WRITE[7] */
    uint32_t fence_event;      /* event select bits */
    uint32_t fence_enable_bit; /* WRITE_ENABLED bit position */
    uint32_t fence_irq_bit;    /* IRQ bit position */
} YudiGpuRingConfig;

typedef struct {
    const YudiGpuRegOps *regs;
    YudiGpuBo *ring_bo;
    YudiGpuBo *fence_bo;
    YudiGpuRingConfig config;
    uint32_t next;         /* local write index in dwords */
    uint32_t rptr_shadow;
    uint32_t last_fence;
    uint32_t submissions;
    unsigned initialized;
    unsigned programmed;
    unsigned poisoned;
    /* A submission may still be in flight.  Set after WPTR publication;
     * cleared only by a proven consumption observation or an explicit
     * reset-owner action, never by fence value alone. */
    unsigned inflight;
    /* Idle timed out: consumption is unknown.  Polling idle may prove drain,
     * but new submissions/WPTR rewrites are refused until then. */
    unsigned timeout_latched;
    /* First platform fault status is preserved for the evidence log; later
     * reports only increment fault_count. */
    uint32_t fault_status;
    uint32_t fault_count;
    unsigned uses_register_rptr;
    /* Lifecycle guard.  magic/generation are written by init/program and are
     * meaningful only together with the module live table. */
    uint32_t magic;
    uint32_t generation;
    /* YUDI_GPU_RING_PROOF_*: what the read pointer observation is based on.
     * Always REGISTER_RPTR when rb_rptr is programmed.  A shadow ring stays
     * NONE until an owner binds a proven invalidate, and until then idle()
     * refuses to clear the timeout/in-flight latch. */
    uint32_t consumption_proof;
    uint32_t invalidate_evidence; /* nonzero id behind PROOF_DEVICE_INVALIDATE */
    unsigned idle_blocked;        /* idle calls refused for lack of proof */
    /* Set before the first CP-init register write of this lifecycle.  One CP
     * start per ring lifecycle; a retry needs a reset-owner retire. */
    unsigned cp_touched;
} YudiGpuRing;

/* Zero-initialize a fresh instance before its first program() call.  Calling
 * init on an initialized/used/retained instance, or on an address that still
 * holds a live ring (for example after memset), returns STATE without clearing
 * anything; only yudi_gpu_ring_retire() may start a new lifecycle. */
int yudi_gpu_ring_init(YudiGpuRing *ring);

/* Validate and program CP_RB_BASE/CNTL/RPTR_ADDR/WPTR (and optional scratch),
 * publish a zeroed fence page and read the initial read pointer.  The caller
 * must already hold the CP idle/reset and own both mappings.  A programmed ring
 * is registered in the live table; a memset object at a live address is
 * refused even though its bytes look fresh. */
int yudi_gpu_ring_program(YudiGpuRing *ring, const YudiGpuRegOps *regs,
                          YudiGpuBo *ring_bo, YudiGpuBo *fence_bo,
                          const YudiGpuRingConfig *config);

/* Append caller-owned words followed by a timestamp fence, publish the ring
 * and advance WPTR.  Returns the new fence sequence in *fence. */
int yudi_gpu_ring_submit_words(YudiGpuRing *ring, const uint32_t *words,
                               uint32_t word_count, uint32_t *fence);

/* Append caller-owned words without a timestamp fence.  The caller must wait
 * with yudi_gpu_ring_idle; *fence is set to zero. */
int yudi_gpu_ring_submit_words_unfenced(YudiGpuRing *ring,
                                        const uint32_t *words,
                                        uint32_t word_count,
                                        uint32_t *fence);

/* Append a CP_INDIRECT_BUFFER packet plus a timestamp fence.  The caller must
 * mark the IB BO dma_active before submission because only its IOVA is known;
 * ring idle/fence completion does not clear that ownership. */
int yudi_gpu_ring_submit_ib(YudiGpuRing *ring, uint64_t ib_iova,
                            uint32_t ib_dwords, uint32_t *fence);

/* Read CP_RB_RPTR, or the fence-page shadow when rb_rptr is zero. */
int yudi_gpu_ring_read_rptr(YudiGpuRing *ring, uint32_t *rptr);

/* Publish the ring and write CP_RB_WPTR.  wptr is in dwords. */
int yudi_gpu_ring_write_wptr(YudiGpuRing *ring, uint32_t wptr);

/* Poll RPTR == WPTR (the CP consumed every submitted word).  This is a
 * consumption proof, not a completion proof; use the timestamp fence for
 * completion.
 *
 * The proof source is part of the contract: a register read pointer is a direct
 * observation, but a shadow dword is unreadable without a proven
 * device-to-CPU invalidate.  Without a proof the call returns
 * YUDI_GPU_RING_BLOCKED, performs no MMIO and keeps timeout_latched/inflight.
 * With a proof a timeout latches both and a later idle may still prove drain and
 * clear them. */
int yudi_gpu_ring_idle(YudiGpuRing *ring, const YudiFenceClock *clock,
                       uint32_t timeout_us);

/* Bind the invalidation evidence behind a shadow read pointer.  evidence_id
 * must be nonzero; the call only records the owner's claim and performs no
 * cache maintenance.  Register-read rings already carry PROOF_REGISTER_RPTR.
 *
 * evidence_id is self-attested: this module cannot check that an invalidate
 * really happened, so the value is only as good as the caller's line.  It is a
 * distinct type of claim from a register read, it is reported as
 * PROOF_DEVICE_INVALIDATE in the audit instead of PROOF_REGISTER_RPTR, and it is
 * bound to one lifecycle generation.  A capability token is deliberately not
 * used: in plain C any token is equally forgeable, so the real boundary is
 * process/privilege separation, which this host model cannot express.  Only the
 * platform owner that performed the maintenance may bind it. */
int yudi_gpu_ring_bind_invalidate(YudiGpuRing *ring, uint32_t evidence_id);

/* Forward a fence/completion timeout observed by the caller.  The fence has
 * no ring back-pointer, so this is explicit; it latches the same unknown-
 * consumption state as yudi_gpu_ring_idle() timeout without poisoning. */
int yudi_gpu_ring_note_timeout(YudiGpuRing *ring);

/* Report a platform SMMU/CP fault after the platform layer has read its
 * evidence.  This performs no MMIO, unmap, page-table or reset operation.
 * The first status is sticky and every report increments fault_count. */
int yudi_gpu_ring_note_fault(YudiGpuRing *ring, uint32_t fault_status);

/* Thin IRQ adapter.  It never programs a mask and never poisons the ring. */
int yudi_gpu_ring_irq_wait(YudiGpuRing *ring, uint32_t irq_mask,
                           uint32_t timeout_us, uint32_t *status);

/* Lifecycle generation of a registered ring; zero when the object holds no
 * live lease.  Read-only. */
uint32_t yudi_gpu_ring_generation(const YudiGpuRing *ring);

/* Nonzero only when this module issued the generation the object carries for
 * that address, and the object still carries it.  It answers "is this ring a
 * ring module lifecycle", not "is it idle" and not "is it mine": a consumer
 * that needs ownership must also bound the object itself.  Read-only. */
int yudi_gpu_ring_live(const YudiGpuRing *ring);

/* Retire a ring.  Reserved for an independent reset owner that has proven the
 * CP quiescent: generation must match the value this module issued for the
 * address, and the call performs no MMIO and no backend operation.  It zeroes
 * the object and frees the live slot; it does not clear dma_active on the BOs,
 * which needs its own quiesce proof.  A wiped object may be retired with the
 * issued generation because the module still remembers it, but a guessed,
 * stale or zero generation is STATE. */
int yudi_gpu_ring_retire(YudiGpuRing *ring, uint32_t generation);

/* PM4 type-7 header with the odd-parity fields used by the pinned msm
 * encoder.  Exposed so tests can cross-check every emitted header. */
uint32_t yudi_gpu_pm4_type7(uint32_t opcode, uint32_t count);

#ifdef __cplusplus
}
#endif
#endif
