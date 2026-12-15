// SPDX-License-Identifier: BSD-2-Clause-Patent
// Gated, single-hypothesis yudi CX power experiment.
//
// yudi-gpupwr=1: read-only GPUCC/RSC audit.
// yudi-gpupwr=2: one ACTIVE RSC ARC vote cx.lvl hlvl=6 (vlvl 0x180), then stop.
// yudi-gpupwr=3: stage 2 plus one CX GDSC collapse-off/on and timed restore.
// No GX, BCR, clock branch, RSCC, GMU, SMMU or firmware access exists here.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi-gpu/yudi_cx_power.h"
#include "yudi_rsc_runtime.h"
#ifdef YUDI_POWER_WRITER_HOST
extern "C" uint32_t yudi_power_host_read(uint32_t base, uint32_t offset,
                                         uint32_t value);
extern "C" void yudi_power_host_write(uint32_t base, uint32_t offset,
                                      uint32_t value);
#endif

namespace {
constexpr uint64_t kGpuCcBase = 0x03d90000;
constexpr uint64_t kGpuCcSize = 0xa000;
constexpr uint64_t kRscBase = 0x17a20000; // apps_rsc drv-2 / apps EE
constexpr uint64_t kRscSize = 0x10000;

struct Mapping {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *words = nullptr;
    uint32_t base = 0;

    bool mapWindow(uint64_t window_base, uint64_t size, bool read_only)
    {
        base = static_cast<uint32_t>(window_base);
        IODeviceMemory *memory = IODeviceMemory::withRange(window_base, size);
        if (!memory) return false;
        const unsigned options = kIOMapAnywhere | kIOMapInhibitCache |
                                  (read_only ? kIOMapReadOnly : 0);
        map = memory->map(options);
        memory->release();
        if (!map) return false;
        words = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        if (!words) {
            map->release();
            map = nullptr;
        }
        return words != nullptr;
    }

    uint32_t read(uint32_t offset) const
    {
        const uint32_t value = words[offset >> 2];
#ifdef YUDI_POWER_WRITER_HOST
        return yudi_power_host_read(base, offset, value);
#else
        return value;
#endif
    }
    void write(uint32_t offset, uint32_t value)
    {
        words[offset >> 2] = value;
#ifndef YUDI_POWER_WRITER_HOST
        __asm__ volatile("dsb sy" ::: "memory");
#endif
#ifdef YUDI_POWER_WRITER_HOST
        yudi_power_host_write(base, offset, value);
#endif
    }
};

uint32_t mmioRead(void *ctx, uint32_t offset)
{
    return static_cast<Mapping *>(ctx)->read(offset);
}

void mmioWrite(void *ctx, uint32_t offset, uint32_t value)
{
    static_cast<Mapping *>(ctx)->write(offset, value);
}

void mmioDelay(void *, uint32_t us) { IODelay(us); }

YudiMmio operations(Mapping *mapping)
{
    YudiMmio io = {};
    io.read = mmioRead;
    io.write = mmioWrite;
    io.udelay = mmioDelay;
    io.ctx = mapping;
    return io;
}

extern "C" char bootsessionuuid_string[37];

unsigned rscTcsAvailable(void *, unsigned tcs)
{
    return yudi_rsc_runtime_tcs_available(tcs);
}

void logTcs(const char *phase, const Mapping *rsc, unsigned tcs)
{
    IOLog("yudi-gpupwr: %s tcs=%u control=%08x status=%08x enable=%08x msgid=%08x addr=%08x data=%08x cmdstatus=%08x\n",
          phase, tcs,
          rsc->read(yudi_rsc_tcs_reg(tcs, YUDI_RSC_CONTROL)),
          rsc->read(yudi_rsc_tcs_reg(tcs, YUDI_RSC_STATUS)),
          rsc->read(yudi_rsc_tcs_reg(tcs, YUDI_RSC_CMD_ENABLE)),
          rsc->read(yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_MSGID)),
          rsc->read(yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_ADDR)),
          rsc->read(yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_DATA)),
          rsc->read(yudi_rsc_cmd_reg(tcs, 0, YUDI_RSC_CMD_STATUS)));
}
} // namespace

extern "C" kern_return_t yudi_gpupwr_probe(void)
{
    unsigned stage = 0, delay = 120;
    if (!PE_parse_boot_argn("yudi-gpupwr", &stage, sizeof(stage)) || !stage)
        return KERN_SUCCESS;
    if (stage > 3) {
        IOLog("yudi-gpupwr: unsupported stage=%u (1 audit, 2 CX vote, 3 CX GDSC)\n", stage);
        return KERN_INVALID_ARGUMENT;
    }
    PE_parse_boot_argn("yudi-gpupwr-delay", &delay, sizeof(delay));
    IOLog("yudi-gpupwr: stage=%u delay=%us; CX-only, no GX/BCR/clock/GMU/SMMU\n",
          stage, delay);
    IOSleep(delay * 1000);

    Mapping cc, rsc;
    // Least privilege: stage1 both RO; stage2 only RSC RW; stage3 both RW.
    if (!cc.mapWindow(kGpuCcBase, kGpuCcSize, stage < 3)) {
        IOLog("yudi-gpupwr: GPUCC map failed\n");
        return KERN_FAILURE;
    }
    if (!rsc.mapWindow(kRscBase, kRscSize, stage < 2)) {
        IOLog("yudi-gpupwr: RSC map failed; no write attempted\n");
        cc.map->release();
        return KERN_FAILURE;
    }

    IOLog("yudi-gpupwr: initial cx_gdscr=%08x cx_hw_ctrl=%08x gx_gdscr=%08x (GX read-only)\n",
          cc.read(YUDI_CX_GDSCR_OFFSET), cc.read(YUDI_CX_HW_CTRL_OFFSET),
          cc.read(0x905c));
    for (unsigned i = 0; i < YUDI_RSC_ACTIVE_TCS_COUNT; ++i)
        logTcs("initial", &rsc, i);

    YudiMmio cc_io = operations(&cc);
    YudiMmio rsc_io = operations(&rsc);
    if (stage == 1) {
        IOLog("yudi-gpupwr: stage=1 audit complete; no write\n");
        rsc.map->release();
        cc.map->release();
        return KERN_SUCCESS;
    }

    bool rscLock = false, acquired = false, selected = false;
    bool cleanupComplete = false, leaseReleased = false;
    unsigned tcs = 99;
    uint32_t original = 0;
    unsigned lockArg = 0;
    PE_parse_boot_argn("yudi-rsc-lock", &lockArg, sizeof(lockArg));
    rscLock = lockArg != 0;
    int rc = 0;
    if (rscLock) {
        rc = yudi_rsc_runtime_initialize();
        if (!rc)
            rc = yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_POWER,
                                                  YUDI_RSC_DRV_APPS, 1);
        if (rc) {
            IOLog("yudi-gpupwr: shared RSC init/register rc=%d state=%u; no TCS access\n",
                  rc, yudi_rsc_runtime_init_state());
            goto out;
        }
        /* Clock remains a known same-DRV writer outside this lock entry.  Its
         * registration must not lower an already upgraded state. */
        if (!rc)
            rc = yudi_rsc_runtime_register_writer(YUDI_RSC_WRITER_GPU_CLOCK,
                                                  YUDI_RSC_DRV_APPS, 0);
        if (rc) {
            IOLog("yudi-gpupwr: known-writer registry rc=%d; no TCS access\n", rc);
            goto out;
        }
        YudiIccLeaseAcquire acquire = {};
        acquire.purpose = YUDI_IL_PURPOSE_BOOT_LOCAL_MUTEX;
        acquire.drv = YUDI_RSC_DRV_APPS;
        acquire.owner_id = YUDI_RSC_WRITER_GPU_POWER;
        acquire.software_generation = 1;
        acquire.tcs = YUDI_IL_TCS_ANY;
        acquire.now = 0;
        acquire.expires_at = UINT64_MAX;
        /* No authenticated plan/transaction hash exists for this single MMIO
         * experiment; keep it zero, matching the keyboard lease binding. */
        acquire.transaction_hash = 0;
        rc = yudi_il_parse_session(bootsessionuuid_string, acquire.session);
        if (!rc) rc = yudi_rsc_runtime_acquire(&acquire);
        if (rc) {
            IOLog("yudi-gpupwr: RSC acquire/session rc=%d; no TCS scan/write\n", rc);
            goto out;
        }
        acquired = true;
    }

    rc = rscLock ? yudi_rsc_find_active_tcs_filtered(&rsc_io, &tcs,
                                                     rscTcsAvailable, nullptr)
                 : yudi_rsc_find_active_tcs(&rsc_io, &tcs);
    if (rc) {
        IOLog("yudi-gpupwr: no idle ACTIVE TCS rc=%d; CX vote not sent\n", rc);
        goto release_out;
    }
    selected = true;
    if (rscLock) {
        rc = yudi_rsc_runtime_bind(YUDI_RSC_WRITER_GPU_POWER, tcs);
        if (rc) {
            IOLog("yudi-gpupwr: RSC bind tcs=%u rc=%d; no command write\n", tcs, rc);
            goto release_out;
        }
    }
    IOLog("yudi-gpupwr: selected tcs=%u; write cx.lvl addr=%05x hlvl=%u (vlvl=0x180)\n",
          tcs, YUDI_CX_CMD_DB_ADDR, YUDI_CX_HLVL_180);
    rc = yudi_rsc_send_single(&rsc_io, tcs, YUDI_CX_CMD_DB_ADDR, YUDI_CX_HLVL_180);
    cleanupComplete = rc == 0;
    logTcs(rc ? "vote-timeout" : "vote-complete", &rsc, tcs);
    IOLog("yudi-gpupwr: CX ARC vote rc=%d\n", rc);

release_out:
    if (rscLock && acquired && !leaseReleased) {
        const bool releaseClean = !selected || cleanupComplete;
        const int releaseRc = yudi_rsc_runtime_release(
            YUDI_RSC_WRITER_GPU_POWER, releaseClean ? 1u : 0u);
        leaseReleased = releaseRc == 0;
        if (releaseRc) {
            const int abandonRc = yudi_rsc_runtime_abandon_after_release_failure(
                YUDI_RSC_WRITER_GPU_POWER);
            const YudiIccRuntime *rt = yudi_rsc_runtime_snapshot();
            IOLog("yudi-gpupwr: RSC release rc=%d abandon=%d selected=%u cleanup=%u "
                  "state=%u; GDSC and further writes blocked\n", releaseRc, abandonRc,
                  selected, cleanupComplete, rt ? rt->state : 0);
            rc = releaseRc;
        } else if (selected && !cleanupComplete) {
            const YudiIccRuntime *rt = yudi_rsc_runtime_snapshot();
            IOLog("yudi-gpupwr: vote incomplete; lease retained tcs=%u blocked=%u "
                  "retained=%u; no cleanup retry or GDSC\n", tcs,
                  tcs < 3 && rt ? rt->tcs_blocked[tcs] : 0,
                  rt ? rt->retained_count : 0);
        }
    }
    /* All mappings and long sleeps below run without the RSC mutex. */
    if (rc || stage == 2 || (rscLock && !leaseReleased)) goto out;

    rc = yudi_cx_gdsc_enable(&cc_io, &original);
    IOLog("yudi-gpupwr: CX GDSC enable rc=%d original=%08x now_gdscr=%08x hw_ctrl=%08x\n",
          rc, original, cc.read(YUDI_CX_GDSCR_OFFSET), cc.read(YUDI_CX_HW_CTRL_OFFSET));
    if (rc) goto out;

    IOSleep(5000);
    IOLog("yudi-gpupwr: held 5s gdscr=%08x hw_ctrl=%08x; setting current-value collapse bit\n",
          cc.read(YUDI_CX_GDSCR_OFFSET), cc.read(YUDI_CX_HW_CTRL_OFFSET));
    rc = yudi_cx_gdsc_collapse(&cc_io, original);
    IOLog("yudi-gpupwr: collapse-write rc=%d final_gdscr=%08x hw_ctrl=%08x; no PWR_ON-off confirmation; parent vote left\n",
          rc, cc.read(YUDI_CX_GDSCR_OFFSET), cc.read(YUDI_CX_HW_CTRL_OFFSET));

out:
    IOLog("yudi-gpupwr: stage=%u end rc=%d; no GX/BCR/clock/GMU/SMMU access\n", stage, rc);
    rsc.map->release();
    cc.map->release();
    return rc ? KERN_FAILURE : KERN_SUCCESS;
}
