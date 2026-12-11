/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read-only yudi GPU SMMU ownership audit.
 *
 * This module never writes SMMU registers. It decodes the real ID registers,
 * derives the context-bank page base exactly like the pinned Xiaomi arm-smmu
 * driver, scans SMR/S2CR routes and records CB state. The FDT values
 * (21 CBs, 24 SMR groups, ACTLR <0,0x7ff,0x32b>) are platform limits/inputs,
 * not proof of current hardware ownership.
 */
#ifndef YUDI_SMMU_AUDIT_H
#define YUDI_SMMU_AUDIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_SMMU_BASE 0x03da0000u
#define YUDI_SMMU_WINDOW_BYTES 0x40000u
#define YUDI_SMMU_FDT_NUM_CB 21u
#define YUDI_SMMU_FDT_NUM_SMR 24u
/* Raw ID1.NUMCB was 22 on the first real read. The array bounds the scan;
 * banks >= FDT_NUM_CB are observed but are NOT eligible for yudi binding
 * because Linux uses the FDT override of 21 context banks. */
#define YUDI_SMMU_MAX_CB 32u
#define YUDI_SMMU_MAX_SMR 24u
#define YUDI_SMMU_TARGET_ROUTES 4u

/* GR0 offsets. */
#define YUDI_SMMU_GR0_SCR0 0x00u
#define YUDI_SMMU_GR0_ID0 0x20u
#define YUDI_SMMU_GR0_ID1 0x24u
#define YUDI_SMMU_GR0_ID2 0x28u
#define YUDI_SMMU_GR0_SGFSR 0x48u
#define YUDI_SMMU_GR0_SGFSYNR0 0x50u
#define YUDI_SMMU_GR0_SGFSYNR1 0x54u
#define YUDI_SMMU_GR0_TLBGSTATUS 0x74u
#define YUDI_SMMU_GR0_SMR(n) (0x800u + 4u * (n))
#define YUDI_SMMU_GR0_S2CR(n) (0xc00u + 4u * (n))
/* GR1 page offsets inside the separate GR1 page at 1 << pgshift; the CB page
 * base is numpage << pgshift. */
#define YUDI_SMMU_GR1_CBAR(n) (0x000u + 4u * (n))
#define YUDI_SMMU_GR1_CBA2R(n) (0x800u + 4u * (n))
/* CB register offsets inside one 4/64 KiB context page. */
#define YUDI_SMMU_CB_SCTLR 0x00u
#define YUDI_SMMU_CB_ACTLR 0x04u
#define YUDI_SMMU_CB_TCR2 0x10u
#define YUDI_SMMU_CB_TTBR0_LO 0x20u
#define YUDI_SMMU_CB_TTBR0_HI 0x24u
#define YUDI_SMMU_CB_TTBR1_LO 0x28u
#define YUDI_SMMU_CB_TTBR1_HI 0x2cu
#define YUDI_SMMU_CB_TCR 0x30u
#define YUDI_SMMU_CB_MAIR0 0x38u
#define YUDI_SMMU_CB_FSR 0x58u
#define YUDI_SMMU_CB_FAR_LO 0x60u
#define YUDI_SMMU_CB_FAR_HI 0x64u

typedef struct {
    void *cookie;
    int (*read32)(void *, size_t offset, uint32_t *value);
} YudiSmmuAuditIo;

typedef enum {
    YUDI_SMMU_AUDIT_OK = 0,
    YUDI_SMMU_AUDIT_INVALID = -1,
    YUDI_SMMU_AUDIT_IO = -2,
    YUDI_SMMU_AUDIT_UNSUPPORTED = -3
} YudiSmmuAuditStatus;

typedef struct {
    uint32_t id0, id1, id2;
    unsigned smr_count;      /* ID0.NUMSMRG */
    unsigned cb_count;       /* ID1.NUMCB */
    unsigned sid_bits;
    unsigned exids;
    unsigned s1_translation;
    unsigned stream_matching;
    unsigned cttw;
    unsigned page_shift;     /* ID1.PAGESIZE ? 16 : 12 */
    unsigned numpage;        /* decoded size used as the CB page base index */
    uint64_t cb_base;        /* numpage << page_shift */
    unsigned input_bits, output_bits;
    unsigned format_4k;
} YudiSmmuGeometry;

typedef struct {
    unsigned slot;
    uint32_t smr, s2cr;
    uint16_t sid, mask;
    unsigned valid;
    unsigned faulted;        /* S2CR type == 2 */
    unsigned available;      /* not valid and FAULT: programmable slot */
    unsigned cb;
    unsigned target_overlap; /* matching set intersects SID 0/1/2/5/0x400 */
    unsigned target_index;    /* first target, YUDI_SMMU_TARGET_ROUTES if none */
} YudiSmmuRoute;

typedef struct {
    unsigned bank;
    uint32_t cbar, cba2r, sctlr, actlr, tcr, tcr2, mair0, fsr;
    uint32_t ttbr0_lo, ttbr0_hi, ttbr1_lo, ttbr1_hi;
    uint32_t far_lo, far_hi;
    unsigned stage2;         /* bank < ID1.NUMS2CB: raw stage-2 layout */
    unsigned fdt_eligible;   /* bank < FDT num-context-banks-override 21 */
    unsigned available;      /* disabled, no fault, CBAR/CBA2R clear */
    unsigned enabled;        /* SCTLR.M */
    unsigned faulted;        /* FSR nonzero */
} YudiSmmuBank;

typedef struct {
    unsigned phase;
    unsigned reads;
    uint32_t scr0, sgfsr, sgfsynr0, sgfsynr1, tlbgstatus;
    unsigned global_fault;
    /* Matches ArmSmmu4K's required global policy: client enabled, GFRE/GFIE
     * and unmatched-stream fault reporting, EXIDS consistent with ID0. */
    unsigned global_policy_ok;
    YudiSmmuGeometry geometry;
    size_t route_count;
    YudiSmmuRoute routes[YUDI_SMMU_MAX_SMR];
    size_t bank_count;
    YudiSmmuBank banks[YUDI_SMMU_MAX_CB];
    unsigned target_overlaps;
    unsigned target_exact;
    unsigned available_slots;
    unsigned available_banks;
    unsigned occupied_banks;
    unsigned enabled_banks;
    unsigned faulted_banks;
} YudiSmmuAudit;

/* Decode and validate IDs without doing MMIO. */
int yudi_smmu_decode(uint32_t id0, uint32_t id1, uint32_t id2,
                     size_t register_bytes, YudiSmmuGeometry *geometry);

/* Read global registers, all implemented SMR/S2CR and all CB state. On error
 * the result retains the phase/reads and whatever was already observed. The
 * caller must provide an exclusive global read context and powered clock. */
int yudi_smmu_audit_run(const YudiSmmuAuditIo *io, size_t register_bytes,
                        YudiSmmuAudit *out);

/* Fixed yudi targets, index 0..3: user 0, LPAC 1, secure 2, GMU 5. */
unsigned yudi_smmu_target_count(void);
int yudi_smmu_target(unsigned index, unsigned *sid, unsigned *mask);

#ifdef __cplusplus
}
#endif
#endif
