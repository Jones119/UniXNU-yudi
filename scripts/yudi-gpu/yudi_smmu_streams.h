/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Stage 8 multi-stream yudi GPU SMMU contract.
 *
 * Scope: the stream table (SMR/S2CR) plan for the reviewed yudi GPU streams,
 * the SID/SSID mapping, one stage-1 domain with its context-bank descriptor,
 * the page-table lifetime, and the read-only fault/error-interrupt record.
 *
 * Everything here is offline unless the caller explicitly grants
 * YUDI_STAGE8_DOMAIN_SMMU through yudi_stage8_authority.h; the default gate is
 * read-only, so program/attach/detach/tables refuse before the first callback.
 * No hardware header, MMIO window, base address or board constant is embedded:
 * the caller supplies the audit-derived geometry (cb_base/page_shift),
 * context-bank descriptor and backend ops. Missing geometry or an invalid
 * mapping returns one fixed error code and never falls back to a default.
 *
 * Evidence rules that shape this contract:
 *   - yudi uses a 4 KiB SMMU page (stage19b audit format_4k) and a single
 *     stage-1 domain; stage-2 and non-4K granule input is UNSUPPORTED here, not
 *     approximated.
 *   - The FDT declares SID 0/1/2/5 with mask 0x400. Substream IDs (SSID) are
 *     not declared by yudi's tree, so ssid_bits==0 is the only shape with
 *     evidence; a nonzero ssid_bits is accepted only as caller input and is
 *     recorded per route as unverified.
 *   - A fault record proves observation only. It does not prove which stream
 *     faulted: FSR/FAR name the bank, and SID reconstruction from FSR is not
 *     used, so the stream candidates are reported as a bitmask and the SID is
 *     marked UNKNOWN.
 */
#ifndef YUDI_SMMU_STREAMS_H
#define YUDI_SMMU_STREAMS_H

#include <stdint.h>

#include "yudi_smmu_audit.h"
#include "yudi_stage8_authority.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_SMMU_STREAM_MAX 4u
#define YUDI_SMMU_STREAM_LEVELS 4u
#define YUDI_SMMU_STREAM_S2CR_TRANSLATE 2u

enum {
    YUDI_SMMU_OK = 0,
    YUDI_SMMU_ERR_INPUT = -410,
    /* Geometry needed to place a route or a context page is absent/unknown. */
    YUDI_SMMU_ERR_GEOMETRY = -411,
    /* SID/SSID/mask/slot/overlap mapping is invalid. */
    YUDI_SMMU_ERR_ROUTE = -412,
    /* More streams than SMR slots, or a bank outside cb_count. */
    YUDI_SMMU_ERR_CAPACITY = -413,
    /* Not authorized: no callback ran. */
    YUDI_SMMU_ERR_AUTHORITY = -414,
    /* Lifecycle order violation or evidence mismatch. */
    YUDI_SMMU_ERR_STATE = -415,
    YUDI_SMMU_ERR_IO = -416,
    /* Read completed and no fault was pending. */
    YUDI_SMMU_ERR_NO_FAULT = -417,
    /* A fault was captured; the domain is poisoned and retained. */
    YUDI_SMMU_ERR_FAULT = -418,
    /* Only a reset owner may release this object, and it refused. */
    YUDI_SMMU_ERR_RETAINED = -419,
    /* Stage-2, non-4K granule or another unproven shape. */
    YUDI_SMMU_ERR_UNSUPPORTED = -420
};

/* One reviewed stream route. slot is the caller-chosen SMR index; this module
 * does not allocate slots on its own. */
typedef struct {
    uint32_t sid;
    uint32_t mask;
    uint32_t ssid;
    uint32_t ssid_mask;
    uint32_t slot;
} YudiSmmuStreamSpec;

typedef struct {
    /* ID0/ID1-derived geometry. smr_count/cb_count/sid_bits must be nonzero;
     * sid_bits is ID0.SID_BITS, cb_base/page_shift come from ID1. */
    uint32_t smr_count;
    uint32_t cb_count;
    uint32_t sid_bits;
    uint32_t ssid_bits;
    uint32_t cb_base;
    uint32_t page_shift;
    /* One stage-1 domain. */
    uint32_t bank;
    uint32_t asid;
    uint32_t actlr;
    uint32_t tcr;
    uint32_t tcr2;
    uint32_t mair0;
    uint32_t mair1;
    uint64_t ttbr0;
    uint64_t ttbr1;
    /* Caller-derived CBAR/CBA2R descriptor. CBA2R[15:0] must carry asid. */
    uint32_t cbar;
    uint32_t cba2r;
    uint32_t stream_count;
    YudiSmmuStreamSpec streams[YUDI_SMMU_STREAM_MAX];
} YudiSmmuStreamConfig;

typedef struct {
    uint32_t slot;
    uint32_t sid;
    uint32_t mask;
    uint32_t ssid;
    uint32_t ssid_mask;
    uint32_t smr;
    uint32_t s2cr;
    uint32_t cb;
    /* Nonzero when ssid_bits != 0: the substream mapping is caller input with
     * no yudi evidence and must be reviewed before any device use. */
    unsigned ssid_unverified;
} YudiSmmuStreamRoute;

typedef struct {
    uint32_t route_count;
    YudiSmmuStreamRoute routes[YUDI_SMMU_STREAM_MAX];
    uint32_t bank;
    uint32_t asid;
    uint32_t cb_page;   /* context-bank register page offset */
    uint32_t gr1_page;  /* GR1 page offset (CBAR/CBA2R window) */
    uint32_t cbar;
    uint32_t cba2r;
    uint32_t actlr;
    uint32_t tcr;
    uint32_t tcr2;
    uint32_t mair0;
    uint32_t mair1;
    uint64_t ttbr0;
    uint64_t ttbr1;
    /* Number of register writes this plan describes. */
    uint32_t writes;
    /* Number of page-table levels the caller must own. */
    uint32_t tables;
} YudiSmmuStreamPlan;

typedef struct {
    void *cookie;
    /* Byte offsets inside the SMMU register window. */
    int (*read32)(void *cookie, uint32_t offset, uint32_t *value);
    int (*write32)(void *cookie, uint32_t offset, uint32_t value);
    /* Page-table backing for this domain. alloc_table must return a unique,
     * 4 KiB-aligned physical page that this domain owns. */
    int (*alloc_table)(void *cookie, uint32_t level, uint64_t *phys);
    int (*free_table)(void *cookie, uint32_t level, uint64_t phys);
    int (*tlb_invalidate)(void *cookie, uint32_t asid);
} YudiSmmuStreamIo;

typedef struct {
    uint32_t sgfsr;
    uint32_t sgfsynr0;
    uint32_t sgfsynr1;
    uint32_t fsr;
    uint32_t far_lo;
    uint32_t far_hi;
    uint32_t count;
    /* Bit i is set when config.streams[i] uses the faulted bank, i.e. it is a
     * candidate. This is not proof that the stream caused the fault. */
    uint32_t candidates;
    unsigned attributed;
    unsigned sid_valid;
} YudiSmmuFaultRecord;

enum {
    YUDI_SMMU_DOMAIN_FRESH = 0,
    YUDI_SMMU_DOMAIN_PLANNED = 1,
    YUDI_SMMU_DOMAIN_TABLES = 2,
    YUDI_SMMU_DOMAIN_PROGRAMMED = 3,
    YUDI_SMMU_DOMAIN_ATTACHED = 4,
    YUDI_SMMU_DOMAIN_DETACHED = 5
};

typedef struct {
    uint32_t magic;
    uint32_t generation;
    uint32_t state;
    uint32_t poisoned;
    uint32_t retained;
    uint32_t faults;
    /* Not owned: the gate is a caller object and must outlive the domain. */
    YudiGpuStage8Gate *gate;
    YudiSmmuStreamConfig config;
    YudiSmmuStreamPlan plan;
    uint64_t tables[YUDI_SMMU_STREAM_LEVELS];
    uint32_t table_count;
    YudiSmmuFaultRecord fault;
} YudiSmmuDomain;

#define YUDI_SMMU_DOMAIN_MAGIC UINT32_C(0x5953444d) /* "YSDM" */

/* Validate geometry and build the stream/context plan. Pure: no I/O and no
 * state. Returns GEOMETRY for absent geometry, CAPACITY for out-of-range
 * counts, ROUTE for an invalid or overlapping mapping or a CBA2R/ASID
 * mismatch, and UNSUPPORTED for a granule the yudi audit does not show
 * (page_shift != 12). */
int yudi_smmu_stream_plan(const YudiSmmuStreamConfig *config,
                          YudiSmmuStreamPlan *plan);

/* Plan one domain. A zero object is accepted once; a live/memset/poisoned
 * object at a live address is refused until the reset owner destroys it with
 * the generation this module issued. No I/O. */
int yudi_smmu_domain_init(YudiSmmuDomain *domain, YudiGpuStage8Gate *gate,
                          const YudiSmmuStreamConfig *config);

/* Allocate one page per level, top-down, under SMMU authority. Any failure
 * after the first allocation poisons and retains the domain: this module never
 * frees a page it cannot prove unused, so only the reset owner reclaims them. */
int yudi_smmu_domain_tables(YudiSmmuDomain *domain,
                            const YudiSmmuStreamIo *io);

/* SCTLR=0, descriptor, TCR/TTBR/MAIR, FSR W1C, ACTLR, TLB invalidate, then
 * require SCTLR==0 and ACTLR readback for an M=0 image. Under authority; every
 * failure after the first write poisons and retains. */
int yudi_smmu_domain_program(YudiSmmuDomain *domain,
                             const YudiSmmuStreamIo *io);

/* Write SMR/S2CR for every planned route. Under authority; any failure poisons
 * and retains. The caller must verify the routes afterwards with
 * yudi_smmu_domain_routes_observe(). */
int yudi_smmu_domain_attach(YudiSmmuDomain *domain,
                            const YudiSmmuStreamIo *io);

/* Read back every planned SMR/S2CR and require an exact match. Read-only; a
 * mismatch is STATE and poisons/retains the domain. */
int yudi_smmu_domain_routes_observe(YudiSmmuDomain *domain,
                                    const YudiSmmuStreamIo *io);

/* Read-only error-interrupt service: capture SGFSR/SGFSYNR and the bound bank
 * FSR/FAR. The first fault is sticky. A pending fault poisons and retains the
 * domain and returns FAULT; a clean read returns NO_FAULT. No register is
 * written and no TLB/maintenance op is performed. */
int yudi_smmu_domain_fault(YudiSmmuDomain *domain,
                           const YudiSmmuStreamIo *io);

/* Reset-owner detach: set every planned S2CR back to FAULT under authority.
 * Requires the issued generation. Does not free tables. */
int yudi_smmu_domain_detach(YudiSmmuDomain *domain,
                            const YudiSmmuStreamIo *io, uint32_t generation);

/* Reset-owner cleanup. Requires the issued generation. Page tables are freed
 * only when the domain is neither poisoned nor retained and io supplies
 * free_table; otherwise they stay the caller's, and *retained_tables (optional)
 * reports how many were left behind. Zeroes the object and frees the slot. */
int yudi_smmu_domain_destroy(YudiSmmuDomain *domain, const YudiSmmuStreamIo *io,
                             uint32_t generation, uint32_t *retained_tables);

/* Read-only lifecycle identity; zero for a fresh or wiped object. */
uint32_t yudi_smmu_domain_generation(const YudiSmmuDomain *domain);

#ifdef __cplusplus
}
#endif
#endif
