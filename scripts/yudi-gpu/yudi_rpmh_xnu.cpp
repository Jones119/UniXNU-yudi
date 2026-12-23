/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real XNU RPMh/RSC register backend for the transport/adapter contract.
 *
 * Binding reads live ADT apps RSC geometry (via the release-platform helper),
 * maps the real RSC DRV window read-write and exposes YudiRpmhRegOps backed by
 * volatile word accesses, barrier and monotonic microsecond time. Binding and
 * ops construction perform no register read or write.
 *
 * yudi_rpmh_xnu_execute() is the only entry that touches the mapped window: it
 * drives yudi_rpmh_transport_execute() with the bound TCS descriptor, so the
 * bounded completion wait, ACK polling and cleanup are the transport's, not a
 * private copy. It is a real write path and is never invoked implicitly. The
 * adapter still requires an explicit platform ops bundle and boot/gate callers;
 * this module installs no default backend, no boot-arg and no XNU call site. */
#include <IOKit/IODeviceMemory.h>
#include <stdint.h>
#include <string.h>

#include "yudi_cx_power.h"
#include "yudi_icc_release_provider.h"
#include "yudi_gmu31_rpmh_ready.h"
#include "yudi_rpmh_xnu.h"

extern "C" int yudi_icc_release_xnu_platform_read(
    YudiIccTopology *topology, const uint8_t **cmd_db, uint32_t *cmd_db_len);
extern "C" uint64_t mach_absolute_time(void);
extern "C" void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *nsecs);
extern "C" void IODelay(unsigned int microseconds);

namespace {

IOMemoryMap *gMap;
volatile uint32_t *gWords;
uint32_t gWindowSize;
YudiRpmhRegOps gOps;
YudiRpmhTcsDesc gDesc;
YudiRpmhTransport gTransport;
unsigned gBound;
uint32_t gDrvId;
int gLastError;

static int xnu_read32(void *ctx, uint32_t offset, uint32_t *value)
{
    (void)ctx;
    if (!gWords || !value || (offset & 3u) || offset > gWindowSize ||
        gWindowSize - offset < 4u)
        return -1;
    *value = gWords[offset >> 2];
    return 0;
}

static int xnu_write32(void *ctx, uint32_t offset, uint32_t value)
{
    (void)ctx;
    if (!gWords || (offset & 3u) || offset > gWindowSize ||
        gWindowSize - offset < 4u)
        return -1;
    gWords[offset >> 2] = value;
    return 0;
}

static int xnu_barrier(void *ctx)
{
    (void)ctx;
    __sync_synchronize();
    return 0;
}

static int xnu_now_us(void *ctx, uint64_t *now)
{
    uint64_t ns = 0;

    (void)ctx;
    if (!now) return -1;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    *now = ns / 1000u;
    return 0;
}

static int xnu_delay_us(void *ctx, uint32_t us)
{
    (void)ctx;
    IODelay(us);
    return 0;
}

/* Keep the provider's reason codes: a missing node is not a mapping failure and
 * a poisoned authority is not geometry. */
static int xnu_provider_error(int rc)
{
    switch (rc) {
    case YUDI_IRP_OK:
        return YUDI_RPMH_XNU_OK;
    case YUDI_IRP_ERR_MISSING_NODE:
        return YUDI_RPMH_XNU_ERR_NODE;
    case YUDI_IRP_ERR_TOPOLOGY:
        return YUDI_RPMH_XNU_ERR_GEOMETRY;
    case YUDI_IRP_ERR_CMD_DB:
        return YUDI_RPMH_XNU_ERR_MAP;
    default:
        return YUDI_RPMH_XNU_ERR_STATE;
    }
}

static int xnu_validate_config(const YudiRpmhXnuConfig *config)
{
    if (config->struct_version != YUDI_RPMH_XNU_CONFIG_VERSION ||
        config->struct_size != (uint32_t)sizeof(*config))
        return YUDI_RPMH_XNU_ERR_INPUT;
    if (config->tcs_id >= 32u || !config->drv_wait_clear ||
        !config->drv_irq_status || !config->drv_irq_clear ||
        !config->clear_timeout_us || !config->poll_interval_us)
        return YUDI_RPMH_XNU_ERR_CONFIG;
    if ((config->drv_wait_clear & 3u) || (config->drv_irq_status & 3u) ||
        (config->drv_irq_clear & 3u))
        return YUDI_RPMH_XNU_ERR_CONFIG;
    return YUDI_RPMH_XNU_OK;
}

} // namespace

extern "C" int yudi_rpmh_xnu_bind(const YudiRpmhXnuConfig *config,
                                  YudiRpmhRegOps *out_ops,
                                  YudiRpmhTcsPlatform *out_platform)
{
    YudiIccTopology topology;
    IODeviceMemory *memory;
    uint64_t tcs_base, end;
    uint64_t window_end;
    int rc;

    gLastError = YUDI_RPMH_XNU_ERR_INPUT;
    if (!config || !out_ops || !out_platform) return gLastError;
    if (gBound) {
        gLastError = YUDI_RPMH_XNU_ERR_BOUND;
        return gLastError;
    }
    rc = xnu_validate_config(config);
    if (rc != YUDI_RPMH_XNU_OK) {
        gLastError = rc;
        return gLastError;
    }
    rc = xnu_provider_error(
        yudi_icc_release_xnu_platform_read(&topology, nullptr, nullptr));
    if (rc != YUDI_RPMH_XNU_OK) {
        gLastError = rc;
        return gLastError;
    }
    if (!topology.drv_window_base || !topology.drv_window_size ||
        !topology.total_tcs || config->tcs_id >= topology.total_tcs) {
        gLastError = YUDI_RPMH_XNU_ERR_GEOMETRY;
        return gLastError;
    }
    tcs_base = (uint64_t)topology.tcs_offset +
               (uint64_t)config->tcs_id * YUDI_RSC_TCS_STRIDE;
    end = tcs_base + YUDI_RSC_CMD_STATUS +
          (uint64_t)(YUDI_RPMH_MAX_COMMANDS - 1u) * YUDI_RSC_CMD_STRIDE + 4u;
    window_end = topology.drv_window_size;
    if ((topology.tcs_offset & 3u) || tcs_base > UINT32_MAX || end > UINT32_MAX ||
        end > window_end ||
        config->drv_wait_clear + 4u > window_end ||
        config->drv_irq_status + 4u > window_end ||
        config->drv_irq_clear + 4u > window_end) {
        gLastError = YUDI_RPMH_XNU_ERR_GEOMETRY;
        return gLastError;
    }

    memory = IODeviceMemory::withRange(topology.drv_window_base,
                                       topology.drv_window_size);
    if (!memory) {
        gLastError = YUDI_RPMH_XNU_ERR_MAP;
        return gLastError;
    }
    gMap = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (!gMap) {
        gLastError = YUDI_RPMH_XNU_ERR_MAP;
        return gLastError;
    }
    gWords = reinterpret_cast<volatile uint32_t *>(gMap->getVirtualAddress());
    if (!gWords) {
        gMap->release();
        gMap = nullptr;
        gLastError = YUDI_RPMH_XNU_ERR_MAP;
        return gLastError;
    }
    gWindowSize = topology.drv_window_size;
    memset(&gOps, 0, sizeof(gOps));
    gOps.ctx = nullptr;
    gOps.read32 = xnu_read32;
    gOps.write32 = xnu_write32;
    gOps.barrier = xnu_barrier;
    gOps.now_us = xnu_now_us;
    gOps.delay_us = xnu_delay_us;
    memset(&gDesc, 0, sizeof(gDesc));
    gDesc.tcs_id = config->tcs_id;
    gDesc.tcs_bit = 1u << config->tcs_id;
    gDesc.tcs_base = (uint32_t)tcs_base;
    gDesc.drv_wait_clear = config->drv_wait_clear;
    gDesc.drv_irq_status = config->drv_irq_status;
    gDesc.drv_irq_clear = config->drv_irq_clear;
    gDesc.clear_timeout_us = config->clear_timeout_us;
    gDesc.poll_interval_us = config->poll_interval_us;
    memset(&gTransport, 0, sizeof(gTransport));
    if (yudi_rpmh_transport_init(&gTransport) != YUDI_RPMH_OK) {
        gWords = nullptr;
        gMap->release();
        gMap = nullptr;
        gWindowSize = 0u;
        gLastError = YUDI_RPMH_XNU_ERR_STATE;
        return gLastError;
    }
    *out_ops = gOps;
    memset(out_platform, 0, sizeof(*out_platform));
    out_platform->rsc_base = 0u;
    out_platform->tcs_offset = topology.tcs_offset;
    out_platform->tcs_stride = YUDI_RSC_TCS_STRIDE;
    out_platform->tcs_id = config->tcs_id;
    out_platform->drv_wait_clear = config->drv_wait_clear;
    out_platform->drv_irq_status = config->drv_irq_status;
    out_platform->drv_irq_clear = config->drv_irq_clear;
    out_platform->clear_timeout_us = config->clear_timeout_us;
    out_platform->poll_interval_us = config->poll_interval_us;
    gBound = 1u;
    gDrvId = topology.drv_id;
    gLastError = YUDI_RPMH_XNU_OK;
    return gLastError;
}

extern "C" int yudi_rpmh_xnu_adapter_ops(YudiRpmhAdapterOps *out_ops)
{
    if (!out_ops) return YUDI_RPMH_XNU_ERR_INPUT;
    if (!gBound) return YUDI_RPMH_XNU_ERR_UNBOUND;
    memset(out_ops, 0, sizeof(*out_ops));
    out_ops->struct_version = YUDI_RPMH_ADAPTER_VERSION;
    out_ops->struct_size = (uint32_t)sizeof(*out_ops);
    out_ops->backend = YUDI_RPMH_BACKEND_PLATFORM;
    out_ops->reg_ops = &gOps;
    return YUDI_RPMH_XNU_OK;
}

extern "C" int yudi_rpmh_xnu_bound(void)
{
    return gBound ? 1 : 0;
}

extern "C" int yudi_rpmh_xnu_platform(YudiRpmhTcsDesc *out_tcs,
                                      const YudiRpmhRegOps **out_ops)
{
    if (!out_tcs || !out_ops) return YUDI_RPMH_XNU_ERR_INPUT;
    if (!gBound) return YUDI_RPMH_XNU_ERR_UNBOUND;
    *out_tcs = gDesc;
    *out_ops = &gOps;
    return YUDI_RPMH_XNU_OK;
}

extern "C" int yudi_rpmh_xnu_execute(const YudiRpmhCommand *commands,
                                     unsigned count, uint32_t timeout_us,
                                     YudiRpmhResult *result)
{
    int rc;

    if (!result) return YUDI_RPMH_XNU_ERR_INPUT;
    memset(result, 0, sizeof(*result));
    if (!gBound) {
        result->error = YUDI_RPMH_XNU_ERR_UNBOUND;
        gLastError = YUDI_RPMH_XNU_ERR_UNBOUND;
        return gLastError;
    }
    if (!commands || !count || count > YUDI_RPMH_MAX_COMMANDS || !timeout_us) {
        result->error = YUDI_RPMH_XNU_ERR_INPUT;
        gLastError = YUDI_RPMH_XNU_ERR_INPUT;
        return gLastError;
    }
    rc = yudi_rpmh_transport_execute(&gTransport, &gDesc, &gOps, commands,
                                     count, timeout_us, result);
    gLastError = rc;
    {
        /* Report YUDI_GMU31_READY_RPMH only when a real TCS execute completed
         * cleanly on DRV2 with nothing retained in flight. */
        YudiGmu31RpmhReadyFacts facts = {
            YUDI_GMU31_RPMH_READY_VERSION,
            (uint32_t)sizeof(YudiGmu31RpmhReadyFacts),
            gBound,
            gDrvId,
            (result->complete_mask != 0u && result->idle_seen != 0u &&
             result->cleanup_complete != 0u)
                ? 1u
                : 0u,
            (result->last_irq_status != 0u || result->complete_mask != 0u) ? 1u
                                                                           : 0u,
            result->retained ? 1u : 0u,
            rc,
        };
        YudiGmu31RpmhReadyResult rpmh_ready;
        (void)yudi_gmu31_rpmh_ready_submit(&facts, &rpmh_ready);
    }
    return rc;
}

extern "C" int yudi_rpmh_xnu_last_error(void)
{
    return gLastError;
}
