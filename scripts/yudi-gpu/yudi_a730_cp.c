/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "yudi_a730_cp.h"

#define YUDI_A730_CP_INIT_WORDS 10u

/* Addresses of CP objects that still own a lifecycle, with the generation this
 * module issued.  memset() cannot reach the table, so a wiped object at a live
 * address cannot be adopted as "fresh" and restarted; the caller must present
 * the issued generation to yudi_a730_cp_reset(). */
#define YUDI_A730_CP_MAX_LIVE 32u

typedef struct {
    YudiA730Cp *cp;
    uint32_t generation;
} CpLiveEntry;

static CpLiveEntry cp_live[YUDI_A730_CP_MAX_LIVE];
static uint32_t cp_lifecycle_counter;

static int cp_slot_find(const YudiA730Cp *cp)
{
    for (unsigned i = 0; i < YUDI_A730_CP_MAX_LIVE; ++i)
        if (cp_live[i].cp == cp) return (int)i;
    return -1;
}

static int cp_slot_free(void)
{
    for (unsigned i = 0; i < YUDI_A730_CP_MAX_LIVE; ++i)
        if (!cp_live[i].cp) return (int)i;
    return -1;
}

static uint32_t cp_next_generation(void)
{
    ++cp_lifecycle_counter;
    if (cp_lifecycle_counter == 0) ++cp_lifecycle_counter;
    return cp_lifecycle_counter;
}

static void zero_bytes(void *p, size_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

/* A fresh object is all-zero.  Field-wise so struct padding cannot decide the
 * answer; anything else (reused garbage, a wiped live object's leftovers) is
 * not ours to initialize. */
static int cp_is_fresh(const YudiA730Cp *cp)
{
    return !cp->fence && !cp->me_init_mask && !cp->writes && !cp->done &&
           !cp->poisoned && !cp->magic && !cp->generation;
}

static const YudiA730A740Diff diff_table[] = {
    {
        "GPU identity",
        "A730v3 chip 0x07030002, gen7-4-0, from yudi stock FDT",
        "A740 A7XX catalog entry",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "SQE microcode",
        "a730_sqe.fw, 74676 B, SHA-256 e67d1829f57fc8326d806234b932dc3b78e28a9940df34c70752f17d5f38b7aa",
        "SQE image shipped with the Adreno740 component",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "CP register offsets",
        "verified yudi gen7_reg.h: RB 0x800-0x807, SQE_CNTL 0x808, SQE_INSTR_BASE 0x830-0x831",
        "NativeAdrenoA740HwInit.h generated from the A7XX XML variants",
        YUDI_A730_DIFF_CONFIGURABLE
    },
    {
        "Ring control word",
        "stock KGSL_RB_SIZE=32 KiB; BUFSZ=ilog2(RB_DWORDS/2), BLKSZ=ilog2(4), fields [7:0]/[12:8]",
        "A740 ring uses 32-byte blocks and 8 KiB..1 MiB rings",
        YUDI_A730_DIFF_CONFIGURABLE
    },
    {
        "CP_ME_INIT payload",
        "A730 fixed gen7 path: mask 0x94b without DMS BIT(11), 3 contexts, 0x20000000, mode 2",
        "a7xx_cp_init values used by Adreno740",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "SQE start",
        "write SQE instruction base then GEN7_CP_SQE_CNTL=1 to clear SQE_HALT before CP init",
        "A740 component has its own service/start sequencing",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "CP scratch and RPTR shadow",
        "RPTR_ADDR targets struct adreno_rb_shadow.rptr in the scratch allocation; pinned gen7 has no CP_SCRATCH 0x885 definition",
        "Adreno740 model clears CP_SCRATCH(2) at dword 0x885",
        YUDI_A730_DIFF_UNVERIFIED
    },
    {
        "CP preemption and BV thread",
        "A730 path disables concurrent binning and never programs a BV ring",
        "A740 programs CP_BV_RB_RPTR_ADDR and preemption records",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "Fence packet",
        "yudi gen7: CP_EVENT_WRITE 0x46 count 4, CACHE_CLEAN 0x31 | BIT(27) | optional BIT(31), 64-bit address + timestamp",
        "A740 uses the same A7XX encoding; IRQ policy may differ",
        YUDI_A730_DIFF_CONFIGURABLE
    },
    {
        "Power-up register list",
        "caller supplies the A730 list IOVA; nothing is embedded here",
        "A740 embeds a 16-entry A7XX power-up list",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "HWCG table",
        "not used by CP init; any A730 table must be derived from yudi data",
        "A740 uses a 54-entry a740_hwcg table",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "CP protect and APRIV",
        "not written in this package; yudi gen7 values are still required",
        "A740 uses the catalog a730_protect table and APRIV registers",
        YUDI_A730_DIFF_UNVERIFIED
    },
    {
        "GMU/HFI precondition",
        "CP init only after the yudi CM3/HFI path and SQE load succeed",
        "A740 GMU service and board-specific bring-up order",
        YUDI_A730_DIFF_MUST_NOT_SUBSTITUTE
    },
    {
        "GPU IRQ",
        "platform passes irq_wait; yudi GPU IRQ 300 is not installed here",
        "A740 board-specific interrupt policy",
        YUDI_A730_DIFF_CONFIGURABLE
    },
    {
        "SMMU geometry",
        "22 hardware context banks, 21 FDT-eligible, caller-owned IOVA",
        "A740 context-bank and ASID geometry",
        YUDI_A730_DIFF_CONFIGURABLE
    },
    {
        "Cache coherency",
        "BO cache_sync is explicit; yudi coherent walk is declared but unproven",
        "A740 write-combined pool and physical-page maintenance policy",
        YUDI_A730_DIFF_CONFIGURABLE
    }
};

void yudi_a730_cp_config_init(YudiA730CpConfig *config, uint64_t sqe_iova,
                              uint64_t pwrup_iova)
{
    if (!config) return;
    zero_bytes(config, sizeof(*config));
    config->sqe_instr_base = YUDI_A730_CP_REF_SQE_INSTR_BASE;
    config->sqe_cntl = 0;
    config->sqe_cntl_value = 0;
    config->dms_enabled = 0;
    config->thread_control_opcode = YUDI_A730_CP_REF_THREAD_CONTROL_OPCODE;
    config->me_init_opcode = YUDI_A730_CP_REF_ME_INIT_OPCODE;
    config->me_init_mask = YUDI_A730_CP_REF_ME_INIT_MASK;
    config->hardware_contexts = YUDI_A730_CP_REF_HW_CONTEXTS;
    config->error_detection = YUDI_A730_CP_REF_ERROR_DETECTION;
    config->operation_mode = YUDI_A730_CP_REF_OPERATION_MODE;
    config->concurrent_bin_disable = YUDI_A730_CP_REF_CONCURRENT_BIN_DISABLE;
    config->sqe_iova = sqe_iova;
    config->pwrup_reglist_iova = pwrup_iova;
    config->sqe_base_programmed = 0;
    config->fenced = 1;
}

static int config_valid(const YudiA730CpConfig *config)
{
    if (!config->sqe_instr_base || config->sqe_instr_base > 0xffffu ||
        config->thread_control_opcode > 0x7f || config->me_init_opcode > 0x7f)
        return 0;
    if (config->sqe_cntl > 0xffffu)
        return 0;
    if (config->sqe_iova == 0 || (config->sqe_iova & 4095u) ||
        config->sqe_iova >= (UINT64_C(1) << 48))
        return 0;
    if (!config->me_init_mask || config->hardware_contexts == 0 ||
        config->hardware_contexts > 0xffffu)
        return 0;
    if (config->pwrup_reglist_iova == 0 ||
        (config->pwrup_reglist_iova & 3u) ||
        config->pwrup_reglist_iova >= (UINT64_C(1) << 48))
        return 0;
    return 1;
}

int yudi_a730_cp_init(YudiA730Cp *cp, const YudiGpuRegOps *regs,
                      YudiGpuRing *ring, const YudiA730CpConfig *config,
                      uint32_t *fence)
{
    uint32_t words[YUDI_A730_CP_INIT_WORDS];
    uint32_t value = 0;
    int slot;

    if (fence) *fence = 0;
    if (!cp) return YUDI_A730_CP_INVALID;
    /* Validate every input before the object or a register is touched.  A
     * refused call must leave done/poisoned/fence/writes intact: erasing them
     * would destroy the only evidence of an earlier failed start. */
    if (!regs || !regs->read_reg || !regs->write_reg || !ring || !config ||
        !fence || !config_valid(config))
        return YUDI_A730_CP_INVALID;
    if (!ring->programmed || ring->poisoned) return YUDI_A730_CP_STATE;
    /* One CP start per ring lifecycle.  A second start would rewrite SQE state
     * whose owner is unknown, so a retry needs a reset-owner ring retire. */
    if (ring->cp_touched) return YUDI_A730_CP_STATE;
    slot = cp_slot_find(cp);
    if (slot >= 0) {
        /* A live lifecycle at this address survives memset.  Wiping the object
         * clears magic/generation but not this table, so the wiped object is a
         * lost owner rather than a fresh one. */
        if (cp->magic != YUDI_A730_CP_MAGIC || cp->generation == 0 ||
            cp->generation != cp_live[slot].generation)
            return YUDI_A730_CP_STATE;
        /* Retained evidence: only yudi_a730_cp_reset() may clear it. */
        if (cp->poisoned || cp->done) return YUDI_A730_CP_STATE;
    } else {
        if (!cp_is_fresh(cp)) return YUDI_A730_CP_STATE;
        slot = cp_slot_free();
        if (slot < 0) return YUDI_A730_CP_STATE;
        zero_bytes(cp, sizeof(*cp));
        cp->magic = YUDI_A730_CP_MAGIC;
        cp->generation = cp_next_generation();
        cp_live[slot].cp = cp;
        cp_live[slot].generation = cp->generation;
    }

    /* From here the CP is touched; the ring records it even if a later step
     * fails, so the lifecycle cannot be restarted without a reset owner. */
    ring->cp_touched = 1;

    if (config->sqe_base_programmed) {
        uint32_t lo = 0, hi = 0;
        uint64_t installed;
        if (regs->read_reg(regs->cookie, config->sqe_instr_base, &lo) ||
            regs->read_reg(regs->cookie, config->sqe_instr_base + 1u, &hi)) {
            cp->poisoned = 1;
            return YUDI_A730_CP_IO;
        }
        installed = (uint64_t)hi << 32 | lo;
        if (installed != config->sqe_iova) {
            cp->poisoned = 1;
            return YUDI_A730_CP_STATE;
        }
    } else {
        if (regs->write_reg(regs->cookie, config->sqe_instr_base,
                            (uint32_t)config->sqe_iova) ||
            regs->write_reg(regs->cookie, config->sqe_instr_base + 1u,
                            (uint32_t)(config->sqe_iova >> 32))) {
            cp->poisoned = 1;
            return YUDI_A730_CP_IO;
        }
        cp->writes += 2;
    }

    if (config->sqe_cntl && config->sqe_cntl_value) {
        if (regs->write_reg(regs->cookie, config->sqe_cntl,
                            config->sqe_cntl_value)) {
            cp->poisoned = 1;
            return YUDI_A730_CP_IO;
        }
        ++cp->writes;
    }

    words[0] = yudi_gpu_pm4_type7(config->thread_control_opcode, 1);
    words[1] = config->concurrent_bin_disable;
    words[2] = yudi_gpu_pm4_type7(config->me_init_opcode, 7);
    /* adreno_gen7.c:123-125: BIT(11) is cleared only when DMS is enabled. */
    words[3] = config->me_init_mask;
    if (config->dms_enabled)
        words[3] &= ~(UINT32_C(1) << 11);
    else
        words[3] |= UINT32_C(1) << 11;
    words[4] = config->hardware_contexts;
    words[5] = config->error_detection;
    words[6] = config->operation_mode;
    words[7] = (uint32_t)config->pwrup_reglist_iova;
    words[8] = (uint32_t)(config->pwrup_reglist_iova >> 32);
    words[9] = UINT32_C(1) << 31;

    if (config->fenced) {
        if (yudi_gpu_ring_submit_words(ring, words, YUDI_A730_CP_INIT_WORDS,
                                       &value) != YUDI_GPU_RING_OK) {
            cp->poisoned = 1;
            return YUDI_A730_CP_IO;
        }
    } else {
        if (yudi_gpu_ring_submit_words_unfenced(
                ring, words, YUDI_A730_CP_INIT_WORDS,
                &value) != YUDI_GPU_RING_OK) {
            cp->poisoned = 1;
            return YUDI_A730_CP_IO;
        }
    }
    /* Every ring word is a CP register write from the device's view. */
    cp->writes += YUDI_A730_CP_INIT_WORDS;
    cp->done = 1;
    cp->fence = value;
    cp->me_init_mask = words[3];
    *fence = value;
    return YUDI_A730_CP_OK;
}

uint32_t yudi_a730_cp_generation(const YudiA730Cp *cp)
{
    if (!cp || cp->magic != YUDI_A730_CP_MAGIC) return 0;
    return cp->generation;
}

int yudi_a730_cp_reset(YudiA730Cp *cp, uint32_t generation)
{
    int slot;

    if (!cp) return YUDI_A730_CP_INVALID;
    slot = cp_slot_find(cp);
    if (slot < 0) return YUDI_A730_CP_STATE;
    /* Compare against the generation this module issued, so a wiped object can
     * still be released by the owner that observed it while a guessed or stale
     * generation cannot. */
    if (generation == 0 || cp_live[slot].generation != generation)
        return YUDI_A730_CP_STATE;
    if (cp->magic == YUDI_A730_CP_MAGIC) {
        if (cp->generation != generation) return YUDI_A730_CP_STATE;
    } else if (cp->generation != 0) {
        return YUDI_A730_CP_STATE;
    }
    /* The reset owner asserts that the CP is stopped and the ring restored;
     * this performs no MMIO and touches nothing outside the object.  "Fresh"
     * here means only the CP-side fields: the ring still records cp_touched
     * and the ring/fence BOs still carry dma_active, which need a ring retire
     * and a legal BO clear respectively.  This call is the only supported
     * cleanup path; editing done/poisoned directly is out of contract. */
    zero_bytes(cp, sizeof(*cp));
    cp_live[slot].cp = 0;
    cp_live[slot].generation = 0;
    return YUDI_A730_CP_OK;
}

const YudiA730A740Diff *yudi_a730_a740_diff(unsigned *count)
{
    if (count) *count = (unsigned)(sizeof(diff_table) / sizeof(diff_table[0]));
    return diff_table;
}
