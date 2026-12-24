/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A730 command-processor start over the abstract ring.
 *
 * A call validates its inputs first and only then initializes *cp, so a
 * refused call (including fence == NULL) leaves poisoned/done/fence/writes
 * untouched.  Starting is a one-shot lifecycle: a fresh zero object is accepted
 * once, and a poisoned or completed object is refused until an independent
 * reset owner calls yudi_a730_cp_reset() with the generation it observed.  A
 * plain memset() erases magic/generation, so the object can no longer show that
 * its evidence belongs to it: like the ring and the adapter, this module keeps
 * the issued generation for the object address in a live table, so a wiped (or
 * freshly zeroed) object at a live address is refused until the reset owner
 * retires the generation it observed.  An object holding foreign bytes is
 * refused outright instead of being adopted.  The ring record is kept as well,
 * so a second start also needs a new ring lifecycle.
 *
 * This module is not a GPU power, reset or firmware driver.  The caller must
 * already have completed the yudi GMU/HFI path, powered GX/core clocks,
 * released the CP reset, loaded and verified a730_sqe.fw at the real IOVA and
 * hold exclusive MMIO.  The module only writes CP_SQE_INSTR_BASE (or checks
 * it), optionally writes CP_SQE_CNTL and submits CP_THREAD_CONTROL plus
 * CP_ME_INIT through the ring.  The default returns a timestamp fence that
 * proves the CP consumed the words; it does not prove the microcode is
 * healthy.  Setting config.fenced to zero submits the same words without a
 * fence, for first bring-up where event writes are not yet trusted; the caller
 * then proves consumption with yudi_gpu_ring_idle.
 *
 * Because only a reset owner clears the poison, retrying after a failed attempt
 * requires that owner to have restored the ring and MMIO preconditions; the
 * module cannot verify that on its own.
 *
 * yudi_a730_cp_reset(generation) is the only supported cleanup path.  Writing
 * done/poisoned/writes (or memset) by hand is outside this module's contract:
 * it does not retire the generation the module issued for the address, so the
 * object is still owned by that lifecycle and the next start is refused or, at
 * best, undefined for the caller.
 *
 * Reset scope: yudi_a730_cp_reset() clears CP-side state only.  The ring's
 * cp_touched mark and the ring/fence BO dma_active marks belong to other
 * owners and still require a ring retire and a legal BO clear; this call does
 * not and cannot clear them.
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

#define YUDI_A730_CP_MAGIC UINT32_C(0x59414350) /* "YACP" */

/* Reference dword offsets, A7XX family.  See the header comment above.
 * yudi-t-oss 202c7eaa479bdee197467e5e9c044a0d07234bf6:
 * drivers/gpu/msm/gen7_reg.h (SHA-256
 * 8cb4a0164428c7b63f6017d7d51a1f493bc9699d7a80cfd868f62ef0286bfa2d). */
#define YUDI_A730_CP_REF_SQE_INSTR_BASE 0x0830u
#define YUDI_A730_CP_REF_SQE_CNTL 0x0808u
#define YUDI_A730_CP_REF_THREAD_CONTROL_OPCODE 0x17u
#define YUDI_A730_CP_REF_ME_INIT_OPCODE 0x48u
/* yudi-t-oss 202c7eaa adreno_gen7.c:108-133.  gen7_4_0 has no ADRENO_DMS
 * feature in adreno-gpulist.h:2118-2121, so the stock path sets BIT(11). */
#define YUDI_A730_CP_REF_ME_INIT_MASK 0x0000094bu
#define YUDI_A730_CP_REF_HW_CONTEXTS 3u
#define YUDI_A730_CP_REF_ERROR_DETECTION 0x20000000u
#define YUDI_A730_CP_REF_OPERATION_MODE 2u
#define YUDI_A730_CP_REF_CONCURRENT_BIN_DISABLE (UINT32_C(1) << 27)

/* Fixed yudi evidence index (all paths under yudi-t-oss 202c7eaa479bdee
 * 197467e5e9c044a0d07234bf6).  Line numbers are from that tree:
 *   drivers/gpu/msm/gen7_reg.h:38-52,127
 *     CP_RB_BASE/BASE_HI/CNTL=0x800..0x802; RPTR_ADDR_LO/HI=0x804/0x805;
 *     RPTR/WPTR=0x806/0x807 (verified on real yudi 33765E75: 0x803 masks bit21);
 *     CP_SQE_CNTL=0x808; SQE_INSTR_BASE_LO/HI=0x830/0x831; BV_RPTR=0xa98.
 *   drivers/gpu/msm/adreno_gen7.c:100-147,634-657,714-768,827-833
 *     THREAD_CONTROL 0x17 payload BIT(27); ME_INIT 0x48 count 7;
 *     mask bits 0,1,3,6,8 and bit 11 only when !dms_enabled;
 *     contexts=3, error=0x20000000, mode=2, pwrup address + BIT(31);
 *     RB_CNTL, BASE, SQE base, then SQE_CNTL=1; CP init idle 2000 ms.
 *   drivers/gpu/msm/adreno_gen7.h:188-193
 *     RB_CNTL BUFSZ [7:0]=ilog2(KGSL_RB_DWORDS>>1),
 *     BLKSZ [12:8]=ilog2(4); CP_INIT_DWORDS=10.
 *   drivers/gpu/msm/adreno_pm4types.h:30,33,39,81,152,167-179,222-228
 *     ME_INIT 0x48, NOP 0x10, WAIT_FOR_IDLE 0x26, EVENT_WRITE 0x46,
 *     INDIRECT_BUFFER_PFE 0x3f, CACHE_CLEAN 0x31, THREAD_CONTROL 0x17,
 *     type7 has 7-bit opcode and payload count with odd parity bits.
 *   drivers/gpu/msm/adreno_gen7_ringbuffer.c:179-181,346-390,449-452
 *     WPTR write is fenced; EVENT_WRITE count 4 writes event/address/ts;
 *     IB PFE count 3 has address lo/hi and dwords.
 *   drivers/gpu/msm/adreno.c:68-98,147-159,2516-2547
 *     SQE file payload skips 4-byte firmware header and is GPU-readonly;
 *     gen7 reads RPTR from scratch, not CP_RB_RPTR; spin_idle checks fault
 *     and adreno_isidle until timeout.
 *   drivers/gpu/msm/adreno.h:1514-1516 and kgsl.h:73-91
 *     ring empty means rptr == wptr; adreno_rb_shadow has rptr/bv_rptr/bv_ts.
 *   drivers/gpu/msm/adreno_gen7.c:599-624
 *     timeout diagnostic reads CP_RB_RPTR, CP_RB_WPTR, RBBM_STATUS(0x210),
 *     RBBM_STATUS3(0x213), RBBM_INT_0_STATUS(0x201), CP_HW_FAULT(0x821).
 *   drivers/gpu/msm/adreno-gpulist.h:2113-2143
 *     gen7_4_0 lacks ADRENO_DMS and names a730_sqe.fw.
 *   drivers/gpu/msm/adreno_gen7.c:298-350
 *     pwrup list is a CPU/GPU lock followed by static pairs and one dynamic
 *     triplet; passing a bare register array is NOT equivalent.
 * UNKNOWN: CP_SCRATCH 0x885 has no pinned gen7 definition; the per-BO CP
 *   domain SID/CB/ASID/IOVA permissions; actual yudi SQE gpuaddr; whether the
 *   caller's power-up list matches the locked/triplet layout; CP-specific
 *   IRQ/fault ownership.  Do not fill these from A740.
 *
 * Stock evidence outside that git tree:
 *   a730_sqe.fw size 74676, SHA-256
 *     e67d1829f57fc8326d806234b932dc3b78e28a9940df34c70752f17d5f38b7aa;
 *     first 4 bytes skipped -> 74672 payload bytes / 18668 dwords.
 *   runtime.dts SHA-256
 *     f8a1f2e8f5ec9306fa8f4b61943e6ad2ecf42339d59d62661d97f6fc4b9226df,
 *     GPU compatible at decoded line ~19200, qcom,chipid=0x7030002 and
 *     qcom,gpu-model=Adreno730v3; SMMU override 21 CB/24 SMR.
 *   gen7_reg.h blob SHA-256
 *     8cb4a0164428c7b63f6017d7d51a1f493bc9699d7a80cfd868f62ef0286bfa2d.
 */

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
    /* Explicit DMS capability.  Must be false for yudi gen7_4_0 unless a
     * later fixed source/runtime observation proves otherwise; when false
     * the stock ME_INIT ordinal sets BIT(11). */
    unsigned dms_enabled;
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
    /* Lifecycle guard: nonzero only for an object this module owns.  A
     * memset() zero across a start attempt removes it, which is exactly the
     * unowned-restart condition the reset-owner rule forbids. */
    uint32_t magic;
    uint32_t generation;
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

/* Start the CP once.  Every argument is validated before *cp or any register is
 * touched: INVALID (bad arguments/config/fence) and STATE (unprogrammed,
 * poisoned or already-used ring, poisoned/done/foreign CP object) leave the
 * object and its poison/fault evidence exactly as they were.  The ring must
 * already be programmed, the CP idle/reset, and the ring must not have carried
 * an earlier CP start in this lifecycle. */
int yudi_a730_cp_init(YudiA730Cp *cp, const YudiGpuRegOps *regs,
                      YudiGpuRing *ring, const YudiA730CpConfig *config,
                      uint32_t *fence);

/* Lifecycle generation of a started/poisoned object; zero for a fresh or
 * memset object.  Read-only. */
uint32_t yudi_a730_cp_generation(const YudiA730Cp *cp);

/* Clear done/poison/writes and return the object to the fresh state.  This is
 * the only supported cleanup path: editing done/poisoned directly is outside
 * the contract and does not retire the issued generation.  Reserved for an
 * independent reset owner that has stopped the CP and restored the ring;
 * generation must match the value this module issued for the address, so a
 * wiped object can still be released while a guessed or stale generation
 * cannot.  It clears CP-side state only: the ring's cp_touched and the BO
 * dma_active marks still require a ring retire and a legal BO clear.  Performs
 * no MMIO. */
int yudi_a730_cp_reset(YudiA730Cp *cp, uint32_t generation);

/* Testable and reviewable A730-vs-A740 difference table. */
const YudiA730A740Diff *yudi_a730_a740_diff(unsigned *count);

#ifdef __cplusplus
}
#endif
#endif
