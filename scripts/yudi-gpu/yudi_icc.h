/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* waipio GPU ICC contribution encoding and gated AMC transport.
 * These votes are one client's contributions, not an aggregated voter. */
#ifndef YUDI_ICC_H
#define YUDI_ICC_H
#include <stdint.h>
#include "yudi_cmd_db.h"
#include "yudi_cx_power.h"
#ifdef __cplusplus
extern "C" {
#endif

enum {
    YUDI_ICC_GEM_NOC_PHANDLE = 0x49,
    YUDI_ICC_GPU_MASTER = 21,
    YUDI_ICC_MC_VIRT_PHANDLE = 0x46,
    YUDI_ICC_EBI_SLAVE = 512,
    YUDI_ICC_GEM_NOC_BASE = 0x19100000,
    YUDI_ICC_GEM_NOC_SIZE = 0xbb800,
    YUDI_ICC_APPS_RSC_BASE = 0x17a20000,
    YUDI_ICC_APPS_RSC_SIZE = 0x10000,
    /* mc_virt is a virtual provider in stock FDT and has no reg window. */
    YUDI_ICC_CMD_DB_BASE = 0x80860000,
    YUDI_ICC_CMD_DB_SIZE = 0x20000,
    YUDI_ICC_DEFAULT_IB_KBPS = 781250u,
    YUDI_ICC_BCM_COUNT = 3,
    YUDI_ICC_MAX_CMDS = 16,
    YUDI_ICC_POLL_COUNT = 100000,
    YUDI_ICC_POLL_US = 100,
    YUDI_ICC_BCM_VOTE_MASK = 0x3fffu,
    YUDI_ICC_BCM_COMMIT = 1u << 30,
    YUDI_ICC_BCM_VALID = 1u << 29,
};

typedef struct {
    const char *name;
    uint32_t address, unit;
    uint16_t width, vcd;
    uint32_t node_id, channels, buswidth, enable_mask;
    uint32_t vote_x, vote_y;
    unsigned valid;
} YudiIccBcm;

typedef struct {
    uint32_t unit;
    uint16_t width, vcd, reserved;
} YudiIccBcmAux;

/* Decode the eight raw BCM aux bytes without normalizing width=0. */
int yudi_icc_bcm_aux_decode(const uint8_t *aux, unsigned bytes,
                            YudiIccBcmAux *out);

enum {
    YUDI_ICC_BIND_OK = 0,
    YUDI_ICC_BIND_LOOKUP = -10,
    YUDI_ICC_BIND_NAME = -11,
    YUDI_ICC_BIND_ADDRESS = -12,
    YUDI_ICC_BIND_AUX = -13,
    YUDI_ICC_BIND_UNIT = -14,
    YUDI_ICC_BIND_INPUT = -15,
};

typedef struct {
    int lookup_rc;
    int bind_rc;
    unsigned name_match, address_match, aux_ok;
    YudiCmdDbEntry entry;
} YudiIccBindResult;

typedef enum {
    YUDI_ICC_BCM_SH0 = 0,
    YUDI_ICC_BCM_MC0 = 1,
    YUDI_ICC_BCM_ACV = 2,
} YudiIccBcmId;

typedef struct {
    uint32_t src_phandle, src_endpoint, dst_phandle, dst_endpoint;
    uint32_t avg_kbps, peak_kbps;
    YudiIccBcm bcms[YUDI_ICC_BCM_COUNT];
} YudiIccPath;

/* MASTER_GFX3D(21) -> SLAVE_EBI1(512), through qns_llcc. qnm_gpu itself is
 * not associated with SH0/MC0/ACV. qns_llcc geometry is 4x16 and ebi 4x4. */
int yudi_icc_path_init(YudiIccPath *, uint32_t avg_kbps, uint32_t peak_kbps);

/* Bind an 8-byte BCM command-db entry after checking its name and address.
 * width=0 is normalized to 1 as in Linux qcom_icc_bcm_init. */
int yudi_icc_bind_entry(YudiIccPath *, unsigned index, const YudiCmdDbEntry *);
int yudi_icc_bind_one(YudiIccPath *, const YudiCmdDb *, unsigned index,
                      YudiIccBindResult *);
int yudi_icc_bind_cmd_db(YudiIccPath *, const YudiCmdDb *);

/* Calculate only this GPU path's contribution. A zero contribution yields
 * vote_x/y=0. ACV enable_mask=8 replaces nonzero Y. The values are not the
 * final shared-voter aggregate and must not be submitted as such. */
int yudi_icc_calculate_contributions(YudiIccPath *);
uint32_t yudi_icc_bcm_data(uint32_t vote_x, uint32_t vote_y,
                           int commit, int valid);

enum {
    YUDI_ICC_TCS_SLEEP = 0,
    YUDI_ICC_TCS_WAKE = 1,
    YUDI_ICC_TCS_ACTIVE = 2,
    YUDI_ICC_TCS_CONTROL = 3,
    YUDI_ICC_TCS_FAST_PATH = 4,
    YUDI_ICC_TCS_TYPES = 5,
};

typedef struct {
    uint32_t offset, count;
} YudiIccTcsGroup;

typedef struct {
    unsigned drv_id, max_tcs, ncpt, total_tcs;
    YudiIccTcsGroup group[YUDI_ICC_TCS_TYPES];
} YudiIccRscConfig;

int yudi_icc_rsc_config_parse(const uint32_t *cells, unsigned count,
                              unsigned drv_id, uint32_t hardware_config,
                              YudiIccRscConfig *);

typedef struct {
    uint32_t control, status, enabled, wait_mask, irq_status;
    uint32_t cmd_msgid[YUDI_ICC_MAX_CMDS];
    uint32_t cmd_addr[YUDI_ICC_MAX_CMDS];
    uint32_t cmd_data[YUDI_ICC_MAX_CMDS];
    uint32_t cmd_status[YUDI_ICC_MAX_CMDS];
} YudiIccTcsSnapshot;

/* command==YUDI_ICC_MAX_CMDS means a TCS-level register. Otherwise command
 * selects one of the 16 command slots. All arithmetic is range-checked. */
int yudi_icc_rsc_reg_offset(uint32_t tcs_base, unsigned tcs,
                            unsigned command, uint32_t reg, uint32_t *out);
int yudi_icc_read_tcs_snapshot_at(const YudiMmio *io, uint32_t tcs_base,
                                  unsigned tcs, YudiIccTcsSnapshot *s);
int yudi_icc_read_tcs_snapshot(const YudiMmio *, unsigned tcs,
                               YudiIccTcsSnapshot *);
/* Up to 16 TCS groups in one DRV; rejects out-of-range slots. */
int yudi_icc_read_tcs_snapshot_n(const YudiMmio *, unsigned tcs,
                                 YudiIccTcsSnapshot *);
/* Compare retained command words; returns 1 equal, 0 changed, -1 invalid. */
int yudi_icc_tcs_cmd_equal(const YudiIccTcsSnapshot *,
                           const YudiIccTcsSnapshot *, unsigned cmd);

/* Program and trigger one idle ACTIVE TCS. wait[i] selects response-request.
 * Every enabled command must report COMPLETE and TCS STATUS must be nonzero
 * within 100000 x 100us (stock RPMh 10s timeout). Timeout leaves registers and does
 * not retry. Success clears this TCS's enable/wait bits and IRQ only.
 * Caller supplies a fully aggregated command list; this is not an ICC voter. */
int yudi_icc_send_batch(const YudiMmio *, unsigned tcs,
                        const uint32_t addresses[], const uint32_t data[],
                        const uint8_t wait[], unsigned count,
                        unsigned *polls);

#ifdef __cplusplus
}
#endif
#endif
