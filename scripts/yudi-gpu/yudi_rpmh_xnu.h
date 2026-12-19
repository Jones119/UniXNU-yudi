/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real XNU RPMh/RSC MMIO backend contract for yudi_rpmh_transport.
 *
 * yudi_rpmh_xnu.cpp reads the live ADT apps RSC geometry, maps the RSC DRV
 * window and exposes YudiRpmhRegOps backed by real word accesses, a barrier and
 * a monotonic microsecond clock. Binding itself performs no register access.
 *
 * Every failure is reported with its own code: a missing ADT node is
 * YUDI_RPMH_XNU_ERR_NODE, a failed window/cmd-db mapping is
 * YUDI_RPMH_XNU_ERR_MAP, invalid caller geometry is YUDI_RPMH_XNU_ERR_CONFIG or
 * YUDI_RPMH_XNU_ERR_GEOMETRY, and a second bind is YUDI_RPMH_XNU_ERR_BOUND.
 * Nothing here substitutes a zero-filled or synthetic success.
 *
 * This header installs no default backend, no boot-arg and no call site. The
 * mapped window is only touched when the caller explicitly invokes
 * yudi_rpmh_xnu_execute(); that call drives yudi_rpmh_transport_execute() and
 * therefore performs a real RPMh write. It is a write path: callers must hold
 * the authorization owned by the ICC commit backend.
 */
#ifndef YUDI_RPMH_XNU_H
#define YUDI_RPMH_XNU_H

#include <stdint.h>

#include "yudi_rpmh_adapter.h"
#include "yudi_rpmh_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YUDI_RPMH_XNU_CONFIG_VERSION 1u

enum {
    YUDI_RPMH_XNU_OK = 0,
    YUDI_RPMH_XNU_ERR_INPUT = -1,
    /* Caller config is invalid (version/size/alignment/zero timeout). */
    YUDI_RPMH_XNU_ERR_CONFIG = -2,
    /* ADT /arm-io, qcom,rpmh-rsc or qcom,cmd-db node is missing. */
    YUDI_RPMH_XNU_ERR_NODE = -3,
    /* The RSC DRV window or the read-only cmd-db window failed to map. */
    YUDI_RPMH_XNU_ERR_MAP = -4,
    /* ADT geometry is inconsistent or the requested TCS is out of range. */
    YUDI_RPMH_XNU_ERR_GEOMETRY = -5,
    /* A backend was already bound in this boot. */
    YUDI_RPMH_XNU_ERR_BOUND = -6,
    /* No successful bind: there is no mapping to read or write. */
    YUDI_RPMH_XNU_ERR_UNBOUND = -7,
    /* Provider authority is poisoned or otherwise unusable (session,
     * generation, replay or previous failure); reboot is required. */
    YUDI_RPMH_XNU_ERR_STATE = -8,
};

/* Caller-selected TCS geometry inside the mapped DRV window. */
typedef struct {
    uint32_t struct_version;
    uint32_t struct_size;
    uint32_t tcs_id;
    uint32_t drv_wait_clear;
    uint32_t drv_irq_status;
    uint32_t drv_irq_clear;
    uint32_t clear_timeout_us;
    uint32_t poll_interval_us;
} YudiRpmhXnuConfig;

/* Read live ADT geometry, map the RSC DRV window and build the ops bundle plus
 * the TCS descriptor. Performs no register access. Returns YUDI_RPMH_XNU_OK or
 * a negative YUDI_RPMH_XNU_ERR_* code.
 *
 * The geometry read is the shared release-platform provider path, which also
 * refreshes that module's global topology snapshot and cmd-db bytes. A bind
 * failure therefore leaves the backend explicitly unbound (YUDI_RPMH_XNU_ERR_
 * NODE/MAP/GEOMETRY/STATE) and never a partially bound window; the provider's
 * boot-lifetime poison and reason code stay authoritative. */
int yudi_rpmh_xnu_bind(const YudiRpmhXnuConfig *config, YudiRpmhRegOps *out_ops,
                       YudiRpmhTcsPlatform *out_platform);

/* Adapter ops bundle for the bound window. Returns YUDI_RPMH_XNU_ERR_UNBOUND
 * before a successful bind. */
int yudi_rpmh_xnu_adapter_ops(YudiRpmhAdapterOps *out_ops);

/* 1 after a successful bind, 0 otherwise. */
int yudi_rpmh_xnu_bound(void);

/* Copy the bound TCS descriptor and ops pointer for a caller that drives the
 * transport or the ICC commit backend itself. No register access. */
int yudi_rpmh_xnu_platform(YudiRpmhTcsDesc *out_tcs,
                           const YudiRpmhRegOps **out_ops);

/* Drive one real transaction through the mapped window: bounded completion
 * wait, ACK/status polling and cleanup. This performs RPMh writes. Returns
 * YUDI_RPMH_XNU_ERR_UNBOUND before a bind, otherwise the transport result
 * (YUDI_RPMH_OK or a negative YUDI_RPMH_ERR_* code). A failed attempt after a
 * register write leaves the backend retained and refuses later calls. */
int yudi_rpmh_xnu_execute(const YudiRpmhCommand *commands, unsigned count,
                          uint32_t timeout_us, YudiRpmhResult *result);

/* Last bind/execute result observed in this boot. */
int yudi_rpmh_xnu_last_error(void);

#ifdef __cplusplus
}
#endif
#endif
