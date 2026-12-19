/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Real XNU RPMh/RSC register backend for the transport/adapter contract.
 *
 * Binding reads live ADT apps RSC geometry (via the release-platform helper),
 * maps the real RSC DRV window read-write and exposes YudiRpmhRegOps backed by
 * volatile word accesses, barrier and monotonic microsecond time. Binding and
 * ops construction perform no register read or write. The adapter still
 * requires an explicit platform ops bundle and boot/gate callers; this module
 * installs no default backend, no boot-arg and no XNU call site. */
#include <IOKit/IODeviceMemory.h>
#include <stdint.h>
#include <string.h>

#include "yudi_cx_power.h"
#include "yudi_icc_release_provider.h"
#include "yudi_rpmh_adapter.h"

extern "C" int yudi_icc_release_xnu_platform_read(
    YudiIccTopology *topology, const uint8_t **cmd_db, uint32_t *cmd_db_len);
extern "C" uint64_t mach_absolute_time(void);
extern "C" void absolutetime_to_nanoseconds(uint64_t abstime, uint64_t *nsecs);
extern "C" void IODelay(unsigned int microseconds);

#define YUDI_RPMH_XNU_CONFIG_VERSION 1u

extern "C" {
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
}

namespace {

IOMemoryMap *gMap;
volatile uint32_t *gWords;
uint32_t gWindowSize;
YudiRpmhRegOps gOps;
unsigned gBound;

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

} // namespace

extern "C" int yudi_rpmh_xnu_bind(const YudiRpmhXnuConfig *config,
                                  YudiRpmhRegOps *out_ops,
                                  YudiRpmhTcsPlatform *out_platform)
{
    YudiIccTopology topology;
    IODeviceMemory *memory;
    uint64_t tcs_base, end;
    uint64_t window_end;

    if (!config || !out_ops || !out_platform || gBound) return -1;
    if (config->struct_version != YUDI_RPMH_XNU_CONFIG_VERSION ||
        config->struct_size != (uint32_t)sizeof(*config))
        return -1;
    if (config->tcs_id >= 32u || !config->drv_wait_clear ||
        !config->drv_irq_status || !config->drv_irq_clear ||
        !config->clear_timeout_us || !config->poll_interval_us)
        return -1;
    if ((config->drv_wait_clear & 3u) || (config->drv_irq_status & 3u) ||
        (config->drv_irq_clear & 3u))
        return -1;
    if (yudi_icc_release_xnu_platform_read(&topology, nullptr, nullptr) != 0)
        return -1;
    if (!topology.drv_window_base || !topology.drv_window_size ||
        !topology.total_tcs || config->tcs_id >= topology.total_tcs)
        return -1;
    tcs_base = (uint64_t)topology.tcs_offset +
               (uint64_t)config->tcs_id * YUDI_RSC_TCS_STRIDE;
    end = tcs_base + YUDI_RSC_CMD_STATUS +
          (uint64_t)(YUDI_RPMH_MAX_COMMANDS - 1u) * YUDI_RSC_CMD_STRIDE + 4u;
    window_end = topology.drv_window_size;
    if ((topology.tcs_offset & 3u) || tcs_base > UINT32_MAX || end > UINT32_MAX ||
        end > window_end ||
        config->drv_wait_clear + 4u > window_end ||
        config->drv_irq_status + 4u > window_end ||
        config->drv_irq_clear + 4u > window_end)
        return -1;

    memory = IODeviceMemory::withRange(topology.drv_window_base,
                                       topology.drv_window_size);
    if (!memory) return -1;
    gMap = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
    memory->release();
    if (!gMap) return -1;
    gWords = reinterpret_cast<volatile uint32_t *>(gMap->getVirtualAddress());
    if (!gWords) {
        gMap->release();
        gMap = nullptr;
        return -1;
    }
    gWindowSize = topology.drv_window_size;
    memset(&gOps, 0, sizeof(gOps));
    gOps.ctx = nullptr;
    gOps.read32 = xnu_read32;
    gOps.write32 = xnu_write32;
    gOps.barrier = xnu_barrier;
    gOps.now_us = xnu_now_us;
    gOps.delay_us = xnu_delay_us;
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
    return 0;
}

extern "C" int yudi_rpmh_xnu_adapter_ops(YudiRpmhAdapterOps *out_ops)
{
    if (!out_ops || !gBound) return -1;
    memset(out_ops, 0, sizeof(*out_ops));
    out_ops->struct_version = YUDI_RPMH_ADAPTER_VERSION;
    out_ops->struct_size = (uint32_t)sizeof(*out_ops);
    out_ops->backend = YUDI_RPMH_BACKEND_PLATFORM;
    out_ops->reg_ops = &gOps;
    return 0;
}

extern "C" int yudi_rpmh_xnu_bound(void)
{
    return gBound ? 1 : 0;
}
