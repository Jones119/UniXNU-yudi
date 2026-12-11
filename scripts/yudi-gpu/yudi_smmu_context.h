/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage21 yudi GMU SMMU context policy.
 *
 * This is the first module allowed to mutate the GPU SMMU. It is deliberately
 * one-shot: bank2/ASID5/slot0 are review inputs derived from the real stage19
 * reset state, not a general allocator. No stream is attached until the
 * disabled context and ACTLR have been read back, and no table/bank resource is
 * released after a mutation attempt. Firmware, CM3, HFI, GX and CP are out of
 * scope.
 */
#ifndef YUDI_SMMU_CONTEXT_H
#define YUDI_SMMU_CONTEXT_H

#include "ArmSmmu4KStreams.h"
#include "yudi_smmu_audit.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_SMMU_GMU_BANK 2u
#define YUDI_SMMU_GMU_SID 5u
#define YUDI_SMMU_GMU_MASK 0x400u
/* ASID is a caller lease. No active context was observed in route19b; this
 * value is not encoded in the FDT or in the SID cells. */
#define YUDI_SMMU_GMU_ASID 5u
#define YUDI_SMMU_GMU_ACTLR 0x32bu
#define YUDI_SMMU_CONTEXT_ACTLR_DELAY_US 100u

enum {
    YUDI_SMMU_CONTEXT_PHASE_REVIEW = 1,
    YUDI_SMMU_CONTEXT_PHASE_IMAGE = 2,
    YUDI_SMMU_CONTEXT_PHASE_ACTLR = 3,
    YUDI_SMMU_CONTEXT_PHASE_TLB = 4,
    YUDI_SMMU_CONTEXT_PHASE_DISABLED_READBACK = 5,
    YUDI_SMMU_CONTEXT_PHASE_ENABLE = 6,
    YUDI_SMMU_CONTEXT_PHASE_ENABLED_READBACK = 7,
    YUDI_SMMU_CONTEXT_PHASE_ATTACH = 8,
    YUDI_SMMU_CONTEXT_PHASE_DONE = 9
};

typedef struct {
    ArmSmmu4KIo raw;
    void (*step)(void *cookie, unsigned phase);
    void *step_cookie;
    void (*delay_us)(void *cookie, unsigned us);
} YudiSmmuContextIo;

typedef struct {
    unsigned phase;
    unsigned bank, slot, asid;
    uint32_t actlr_before, actlr_after, actlr_delayed;
    unsigned context_enabled;
    unsigned attached;
    unsigned poisoned;
    unsigned retain_resources;
    unsigned keep_cx;
    ArmSmmu4KProgramResult program;
    ArmSmmu4KStreamResult streams;
    ArmSmmu4KStreamState stream_state;
    /* Second full ownership snapshot, kept with the result so the caller can
     * allocate the whole one-shot result statically on a small kernel stack. */
    YudiSmmuAudit fresh;
} YudiSmmuContextResult;

/* Validate the reviewed snapshot: global fault policy, FDT-eligible disabled
 * bank, exact target-route non-overlap and the chosen faulted slot. */
ArmSmmu4KStatus yudi_smmu_context_review(const YudiSmmuAudit *audit,
                                         unsigned bank, unsigned sid,
                                         unsigned mask, unsigned slot);

/* Choose the first available faulted slot after proving no valid route
 * overlaps sid/mask. Does not touch MMIO. */
ArmSmmu4KStatus yudi_smmu_context_select(const YudiSmmuAudit *audit,
                                         unsigned bank, unsigned sid,
                                         unsigned mask, unsigned *slot);

/* Refuse an ASID installed in TTBR0/1 of another enabled bank. Disabled
 * TTBR values are UNKNOWN and are not ownership evidence. */
ArmSmmu4KStatus yudi_smmu_context_review_asid(const YudiSmmuAudit *audit,
                                              unsigned asid);

/* SID5 masters must be silent: CM3 held in reset, no firmware-init result and
 * HFI control not started. Values are raw stage17 GMU registers. */
ArmSmmu4KStatus yudi_smmu_context_gmu_quiescent(uint32_t cm3_reset,
                                                 uint32_t fw_init,
                                                 uint32_t hfi_status);

ArmSmmu4KStatus yudi_smmu_context_io_init(
    YudiSmmuContextIo *io, const ArmSmmu4KIo *raw,
    void (*step)(void *cookie, unsigned phase), void *step_cookie,
    void (*delay_us)(void *cookie, unsigned us));

/* Program one already-reviewed disabled bank, write/read/delay-read ACTLR,
 * invalidate ASID translations, verify the complete image while M=0, enable,
 * check FSR, then attach exactly one masked SID route.
 *
 * Arguments must be valid before any MMIO access. Once a context write has
 * been attempted, every failure poisons the one-shot state and sets both
 * retain_resources and keep_cx. The caller must not free the table pool,
 * release the bank/stream lease or collapse CX. On success the same retention
 * applies while the context is active. A failure in review/argument validation
 * has no mutation and no retention claim.
 */
ArmSmmu4KStatus yudi_smmu_context_start(
    YudiSmmuContextIo *io, const YudiSmmuAudit *audit, unsigned bank,
    unsigned slot, unsigned asid, const ArmSmmu4KContextConfig *config,
    unsigned poll_budget, YudiSmmuContextResult *out);

#ifdef __cplusplus
}
#endif
#endif
