/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* yudi/SM8475 gen7-4-0 GMU bootstrap slice.
 *
 * This is deliberately not an IOKit driver.  The platform layer must establish
 * real clocks/resets, RPMh votes, SMMU translations and owned windows before
 * setting prerequisites_ready.  This code only sequences register writes and
 * bounded polls from Xiaomi's yudi-t-oss gen7 driver.
 */
#ifndef YUDI_GMU_H
#define YUDI_GMU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_GMU_WINDOW_GMU,
    YUDI_GMU_WINDOW_RSCC,
    YUDI_GMU_WINDOW_PDC,
    YUDI_GMU_WINDOW_GPU,
    YUDI_GMU_WINDOW_CX_MISC,
    YUDI_GMU_WINDOW_COUNT
};

/* dword offsets from drivers/gpu/msm/gen7_reg.h at
 * Xiaomi yudi-t-oss 202c7eaa479bdee197467e5e9c044a0d07234bf6. */
enum {
    YUDI_GMU_CM3_SYSRESET = 0x1f800,
    YUDI_GMU_CM3_BOOT_CONFIG = 0x1f801,
    YUDI_GMU_CM3_FW_INIT_RESULT = 0x1f81c,
    YUDI_GMU_CM3_CFG = 0x1f82d,
    YUDI_GMU_CM3_FALNEXT_INTF = 0x1f8f1,
    YUDI_GMU_CM3_FAL_INTF = 0x1f8f0,
    /* gen7_gmu_register_config uses w21=0x1f400 plus 0x5cd/0x5ce/0x5cf. */
    YUDI_GMU_GENERAL_8 = 0x1f9cd,
    YUDI_GMU_GENERAL_9 = 0x1f9ce,
    YUDI_GMU_GENERAL_10 = 0x1f9cf,
    YUDI_GMU_HFI_CTRL_STATUS = 0x1f980,
    YUDI_GMU_HFI_QTBL_INFO = 0x1f984,
    YUDI_GMU_HFI_QTBL_ADDR = 0x1f985,
    YUDI_GMU_HFI_CTRL_INIT = 0x1f986,
    YUDI_GMU_SYS_BUS_CONFIG = 0x1f40f,
    YUDI_GMU_ICACHE_CONFIG = 0x1f400,
    YUDI_GMU_DCACHE_CONFIG = 0x1f401,
    YUDI_GMU_AHB_FENCE_RANGE_0 = 0x23b11,
    YUDI_GPU_GBIF_HALT = 0x3c45,
    YUDI_GPU_CX_MISC_TCM_RET_CNTL = 0x39
};

enum {
    YUDI_GMU_REGION_ITCM = 1,
    YUDI_GMU_REGION_CACHE = 2,
    YUDI_GMU_REGION_DTCM = 3,
    YUDI_GMU_REGION_NONCACHED_KERNEL = 4,
    YUDI_GMU_REGION_NONCACHED_EXTENDED = 5,
    YUDI_GMU_REGION_NONCACHED_USER = 6
};

enum {
    YUDI_GMU_BLK_PREALLOC_REQ = 1,
    YUDI_GMU_BLK_PREALLOC_PERSIST_REQ = 7
};

typedef enum {
    YUDI_GMU_OK = 0,
    YUDI_GMU_INVALID,
    YUDI_GMU_PREREQUISITE,
    YUDI_GMU_IO,
    YUDI_GMU_TIMEOUT,
    YUDI_GMU_POISONED,
    YUDI_GMU_NO_SPACE,
    YUDI_GMU_FIRMWARE,
    YUDI_GMU_VERIFY
} YudiGmuStatus;

typedef enum {
    YUDI_GMU_STAGE_NONE = 0,
    YUDI_GMU_STAGE_PREREQUISITE,
    YUDI_GMU_STAGE_PREPARE,
    YUDI_GMU_STAGE_FW_LOAD,
    YUDI_GMU_STAGE_FW_INIT,
    YUDI_GMU_STAGE_HFI,
    YUDI_GMU_STAGE_HFI_STATUS
} YudiGmuStage;

/* ddr_commit result convention. Only YUDI_GMU_DDR_COMMITTED permits releasing
 * CM3. YUDI_GMU_DDR_REJECTED is a deterministic refusal before any RPMh/DDR
 * request was submitted: there is no outstanding vote, so the session stays
 * retryable and is not poisoned. Pending and timeout mean a request may be
 * outstanding and completion was not proven, so they poison the session.
 * Negative values and unknown positive values are hard I/O failures and also
 * poison. */
enum {
    YUDI_GMU_DDR_COMMITTED = 0,
    YUDI_GMU_DDR_PENDING = 1,
    YUDI_GMU_DDR_TIMEOUT = 2,
    YUDI_GMU_DDR_REJECTED = 3
};

typedef struct {
    void *cookie;
    int (*read32)(void *, unsigned window, uint32_t reg, uint32_t *value);
    int (*write32)(void *, unsigned window, uint32_t reg, uint32_t value);
    int (*barrier)(void *);
    /* Synchronously commits the stock first-boot DDR IB vote and returns 0
     * only after the platform proves that the request completed. No generic
     * boolean prerequisite may stand in for this transfer. Report
     * YUDI_GMU_DDR_REJECTED only when the request was refused before issuing
     * any RPMh/DDR command and no vote can be outstanding; the caller may fix
     * prerequisites and retry. YUDI_GMU_DDR_PENDING / YUDI_GMU_DDR_TIMEOUT mean
     * submission is possible but completion is unproven and are not retryable
     * in this session; negative or unknown values are hard failures. */
    int (*ddr_commit)(void *, uint32_t ib_kbps);
    void (*wait_us)(void *, unsigned microseconds);
    /* Called only for nonzero payload blocks; destination is platform-owned. */
    int (*load_block)(void *, unsigned region, uint32_t address,
                      const void *data, size_t bytes);
    /* Zero-length type 1/7 firmware metadata. The platform reserves GMU VA
     * and returns 0 only when the mapping is owned and usable. Exact duplicate
     * requests are suppressed by this module; it never frees the reservation. */
    int (*prealloc_block)(void *, unsigned region, uint32_t address,
                          uint32_t bytes, unsigned persistent);
} YudiGmuOps;

typedef struct {
    const uint8_t *firmware;
    size_t firmware_bytes;
    uint64_t hfi_table_iova;
    uint32_t log_iova;
    uint32_t chipid;
    unsigned gen7_6_0;
    unsigned prerequisites_ready;
    unsigned poll_count;
} YudiGmuConfig;

typedef struct {
    uint32_t address;
    uint32_t bytes;
    uint32_t region;
    uint32_t persistent;
} YudiGmuPrealloc;

typedef struct {
    uint32_t magic;
    unsigned firmware_loaded;
    unsigned prepared;
    unsigned poisoned;
    unsigned fw_ready;
    unsigned hfi_ready;
    unsigned prealloc_count;
    YudiGmuPrealloc prealloc[16];
} YudiGmuDevice;

typedef enum {
    YUDI_GMU_EVIDENCE_UNKNOWN = 0,
    YUDI_GMU_EVIDENCE_HOST_ONLY = 1,
    YUDI_GMU_EVIDENCE_STATIC_ONLY = 2,
    YUDI_GMU_EVIDENCE_STALE = 3,
    YUDI_GMU_EVIDENCE_CURRENT = 4,
    YUDI_GMU_EVIDENCE_VERIFIED = 5,
    YUDI_GMU_EVIDENCE_LEASED = 6
} YudiGmuEvidenceState;

typedef enum {
    YUDI_GMU_DDR_STATE_NOT_RUN = 0,
    YUDI_GMU_DDR_STATE_COMPLETE = 1,
    YUDI_GMU_DDR_STATE_PENDING = 2,
    YUDI_GMU_DDR_STATE_TIMEOUT = 3,
    YUDI_GMU_DDR_STATE_REJECTED = 4,
    YUDI_GMU_DDR_STATE_FAILED = 5,
    YUDI_GMU_DDR_STATE_UNKNOWN = 6
} YudiGmuDdrState;

typedef enum {
    YUDI_GMU_TRANSPORT_NOT_RUN = 0,
    YUDI_GMU_TRANSPORT_COMPLETE = 1,
    YUDI_GMU_TRANSPORT_PARTIAL = 2,
    YUDI_GMU_TRANSPORT_FAILED = 3,
    YUDI_GMU_TRANSPORT_RETAINED = 4,
    YUDI_GMU_TRANSPORT_UNKNOWN = 5
} YudiGmuTransportState;

typedef enum {
    YUDI_GMU_CLEANUP_NOT_RUN = 0,
    YUDI_GMU_CLEANUP_COMPLETE = 1,
    YUDI_GMU_CLEANUP_FAILED = 2,
    YUDI_GMU_CLEANUP_RETAINED = 3,
    YUDI_GMU_CLEANUP_UNKNOWN = 4
} YudiGmuCleanupState;

enum {
    YUDI_GMU_BLOCK_NONE = 0u,
    YUDI_GMU_BLOCK_ABI = 1u << 0,
    YUDI_GMU_BLOCK_SESSION = 1u << 1,
    YUDI_GMU_BLOCK_WRITERS = 1u << 2,
    YUDI_GMU_BLOCK_DDR = 1u << 3,
    YUDI_GMU_BLOCK_TRANSPORT = 1u << 4,
    YUDI_GMU_BLOCK_CLEANUP = 1u << 5,
    YUDI_GMU_BLOCK_GENERATION = 1u << 6,
    YUDI_GMU_BLOCK_HARDWARE_PRECONDITIONS = 1u << 7,
    YUDI_GMU_BLOCK_FIRMWARE = 1u << 8
};

#define YUDI_GMU_RELEASE_EVIDENCE_VERSION 2u

/* Independent expected/high-water values owned by the platform ledger and
 * topology snapshot, not copied from the release-evidence observation.  All
 * fields must be nonzero.  A future authenticated collector must bind these
 * to their source hashes and monotonic ledger; this struct alone is not proof
 * of authenticity. */
typedef struct {
    uint64_t session_id;
    uint64_t boot_session_generation;
    uint64_t minimum_read_sequence;
    uint64_t software_ledger_generation;
    uint64_t topology_revision;
} YudiGmuReleaseExpected;

/* Stage31 platform evidence, collected and owned by the caller. This module
 * never invents values and never performs ICC/RPMh/SMMU operations. VERIFIED
 * means direct evidence for the current boot/session; CURRENT is deliberately
 * insufficient for writer-registry and memory-session release evidence.
 * HOST_ONLY and STATIC_ONLY can never authorize CM3 release. */
typedef struct {
    uint32_t struct_version;
    uint32_t evidence_size;

    uint64_t session_id;
    uint64_t boot_session_generation;
    uint64_t read_sequence;

    uint64_t software_ledger_generation;
    uint64_t observed_software_generation;
    uint64_t topology_revision;
    uint64_t lease_id;

    uint32_t writer_registry_state; /* YudiGmuEvidenceState */
    uint32_t tcs_lease_state;       /* YudiGmuEvidenceState */
    uint32_t ddr_state;             /* YudiGmuDdrState */
    uint32_t transport_state;       /* YudiGmuTransportState */
    uint32_t cleanup_state;         /* YudiGmuCleanupState */

    uint64_t generation_before;
    uint64_t generation_after;

    uint32_t pdc_aop_state;         /* YudiGmuEvidenceState */
    uint32_t gbif_halt_state;       /* YudiGmuEvidenceState */
    uint32_t clock_reset_state;     /* YudiGmuEvidenceState */
    uint32_t smmu_state;            /* YudiGmuEvidenceState */
    uint32_t firmware_prealloc_state;
    uint32_t memory_session_state;
} YudiGmuReleaseEvidence;

typedef struct {
    YudiGmuStage stage;
    uint32_t last_register;
    uint32_t last_value;
    uint32_t fw_init_result;
    uint32_t hfi_status;
    unsigned polls;
    unsigned prepare_readbacks;
    unsigned metadata_blocks;
    unsigned prealloc_requests;
    unsigned prealloc_ignored;
    unsigned loaded_blocks;
    size_t loaded_bytes;
    unsigned ddr_commit_called;
    int ddr_commit_result;
    unsigned cm3_release_attempted;
    unsigned release_blocked;
    uint32_t release_reason;
} YudiGmuResult;

void yudi_gmu_init(YudiGmuDevice *);

/* Stock gen7 chipid and GMU log GENERAL_8 encodings. The log address must be
 * 4 KiB aligned; 16 KiB is encoded as (4 - 1) in the low byte. */
uint32_t yudi_gmu_prepare_chipid(uint32_t chipid, unsigned gen7_6_0);
uint32_t yudi_gmu_prepare_log_value(uint32_t log_iova);

/* Programs the deterministic boot inputs, but does not release CM3 reset.
 * firmware may be NULL here when loading is done separately. */
YudiGmuStatus yudi_gmu_prepare(YudiGmuDevice *, const YudiGmuOps *,
                               const YudiGmuConfig *, YudiGmuResult *);

/* Validates metadata and loads the four required yudi ITCM/cache/DTCM
 * payloads through load_block. Metadata-only input may finish prealloc retry
 * but leaves firmware_loaded=0. A partial/missing/unexpected payload poisons
 * the session because the caller cannot release DMA yet. */
YudiGmuStatus yudi_gmu_load_firmware(YudiGmuDevice *, const YudiGmuOps *,
                                    const uint8_t *, size_t, YudiGmuResult *);

/* Requires prepared firmware, CM3_SYSRESET=1, FW_INIT_RESULT=0 and
 * HFI_CTRL_INIT=0, then synchronously commits the explicit stock DDR IB
 * (781250 KB/s at yudi's default pwrlevel 11) before the sole release write.
 * poll_count is at most 1000 at 100us intervals (stock 100ms timeout).
 * A failed commit poisons the session before CM3 release; a release/poll
 * failure also poisons it and never reasserts reset, preserving the scene
 * for postmortem. This function never writes HFI_CTRL_INIT. */
YudiGmuStatus yudi_gmu_start(YudiGmuDevice *, const YudiGmuOps *,
                             uint32_t ddr_ib_kbps, unsigned poll_count,
                             YudiGmuResult *);

/* Returns a bitmask of YUDI_GMU_BLOCK_* without MMIO or mutation. out_status
 * optionally receives the recommended start result: REJECTED and unproven
 * post-submit states poison, stale/missing pre-submit evidence does not.
 * Stage31 callers must use yudi_gmu_start_stage31(), not yudi_gmu_start(). */
uint32_t yudi_gmu_release_evidence_check(const YudiGmuReleaseExpected *,
                                          const YudiGmuReleaseEvidence *,
                                          YudiGmuStatus *out_status);

/* Same release/FW_INIT state machine as yudi_gmu_start(), but the DDR/RPMh
 * transaction has already been performed by the platform and its evidence is
 * mandatory. ops->ddr_commit is not called and may be NULL. No HFI INIT/command
 * is sent. Blocked evidence produces no CM3 write; post-submit uncertainty
 * poisons the device. On success only then is CM3_SYSRESET written once. */
YudiGmuStatus yudi_gmu_start_stage31(YudiGmuDevice *, const YudiGmuOps *,
                                     const YudiGmuReleaseExpected *,
                                     const YudiGmuReleaseEvidence *,
                                     unsigned poll_count, YudiGmuResult *);

/* Writes HFI_CTRL_INIT=1 and polls HFI_CTRL_STATUS bit0. */
YudiGmuStatus yudi_gmu_start_hfi(YudiGmuDevice *, const YudiGmuOps *,
                                 unsigned poll_count, YudiGmuResult *);

#ifdef __cplusplus
}
#endif
#endif
