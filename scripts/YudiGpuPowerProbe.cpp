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

namespace {
constexpr uint64_t kGpuCcBase = 0x03d90000;
constexpr uint64_t kGpuCcSize = 0xa000;
constexpr uint64_t kRscBase = 0x17a20000; // apps_rsc drv-2 / apps EE
constexpr uint64_t kRscSize = 0x10000;

struct Mapping {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *words = nullptr;

    bool mapWindow(uint64_t base, uint64_t size, bool read_only)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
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

    uint32_t read(uint32_t offset) const { return words[offset >> 2]; }
    void write(uint32_t offset, uint32_t value)
    {
        words[offset >> 2] = value;
        __asm__ volatile("dsb sy" ::: "memory");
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

    unsigned tcs = 99;
    uint32_t original = 0;
    int rc = yudi_rsc_find_active_tcs(&rsc_io, &tcs);
    if (rc) {
        IOLog("yudi-gpupwr: no idle ACTIVE TCS rc=%d; CX vote not sent\n", rc);
        goto out;
    }
    IOLog("yudi-gpupwr: selected tcs=%u; write cx.lvl addr=%05x hlvl=%u (vlvl=0x180)\n",
          tcs, YUDI_CX_CMD_DB_ADDR, YUDI_CX_HLVL_180);
    rc = yudi_rsc_send_single(&rsc_io, tcs, YUDI_CX_CMD_DB_ADDR, YUDI_CX_HLVL_180);
    logTcs(rc ? "vote-timeout" : "vote-complete", &rsc, tcs);
    IOLog("yudi-gpupwr: CX ARC vote rc=%d\n", rc);
    if (rc || stage == 2) goto out;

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
