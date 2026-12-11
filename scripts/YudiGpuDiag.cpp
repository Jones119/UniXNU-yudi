// SPDX-License-Identifier: BSD-2-Clause-Patent
// yudi GPUCC read-only bring-up snapshot.
//
// This is deliberately not a GMU driver. Stage 1 maps only GPUCC at
// 0x3d90000+0xa000 and reads clock/GDSC status. It does not access the GMU
// window, enable regulators/clocks, release reset, load firmware or allocate
// GPU memory. Higher stages must not be added until stage 1 proves that the
// clock-controller window is accessible on the running XNU build.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

namespace {
constexpr uint64_t kGpuCcBase = 0x03d90000;
constexpr uint64_t kGpuCcSize = 0xa000;
// gen7_reg.h's KGSL regmap offsets are 32-bit word offsets in the GPU's
// 0x3d00000 window. GPUCC starts at 0x3d90000 (bias 0x90000):
//   (0x26442 << 2) - 0x90000 = 0x99108 - 0x90000 = 0x9108
//   (0x26541 << 2) - 0x90000 = 0x99504 - 0x90000 = 0x9504
// The other six are byte offsets in gpucc-waipio.c's regmap (cmd_rcgr and
// cmd_rcgr+4 for cfg), so they are divided by four only for the word index.
constexpr uint32_t kCxGdscr = 0x9108 >> 2;
constexpr uint32_t kGxDomainMisc3 = 0x9504 >> 2;
constexpr uint32_t kCxGmuClock = 0x913c >> 2;
constexpr uint32_t kGxGmuClock = 0x90bc >> 2;
constexpr uint32_t kGmuRcgCmd = 0x9318 >> 2;
constexpr uint32_t kGmuRcgCfg = 0x931c >> 2;
constexpr uint32_t kXoRcgCmd = 0x9010 >> 2;
constexpr uint32_t kXoRcgCfg = 0x9014 >> 2;
static_assert(((0x26442u << 2) - 0x90000u) == 0x9108u);
static_assert(((0x26541u << 2) - 0x90000u) == 0x9504u);

struct Mapping {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *words = nullptr;
    bool mapWindow()
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(kGpuCcBase, kGpuCcSize);
        if (!memory) return false;
        map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
        memory->release();
        if (!map) return false;
        words = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        if (!words) {
            map->release();
            map = nullptr;
        }
        return words != nullptr;
    }
};

bool bootArg(const char *name, unsigned *value)
{
    return PE_parse_boot_argn(name, value, sizeof(*value));
}
} // namespace

extern "C" kern_return_t yudi_gpu_diag_probe(void)
{
    unsigned stage = 0, delay = 25;
    if (!bootArg("yudi-gmu", &stage) || stage == 0)
        return KERN_SUCCESS;
    if (stage != 1) {
        IOLog("yudi-gmu: stage=%u unsupported; only read-only stage=1 exists\n", stage);
        return KERN_INVALID_ARGUMENT;
    }
    bootArg("yudi-gmu-delay", &delay);
    IOSleep(delay * 1000);

    Mapping cc;
    if (!cc.mapWindow()) {
        IOLog("yudi-gmu: GPUCC map failed base=0x%llx size=0x%llx\n",
              kGpuCcBase, kGpuCcSize);
        return KERN_FAILURE;
    }
    struct Register { const char *name; uint32_t offset; };
    static const Register registers[] = {
        {"cx_gdscr", kCxGdscr << 2},
        {"gx_domain_misc3", kGxDomainMisc3 << 2},
        {"cx_gmu_clk", kCxGmuClock << 2},
        {"gx_gmu_clk", kGxGmuClock << 2},
        {"gmu_rcg_cmd", kGmuRcgCmd << 2},
        {"gmu_rcg_cfg", kGmuRcgCfg << 2},
        {"xo_rcg_cmd", kXoRcgCmd << 2},
        {"xo_rcg_cfg", kXoRcgCfg << 2},
        // Extended read-only snapshot: authoritative CX status source for
        // the stock hw-ctrl node, GX control and the clocks/resets needed by
        // the M1 ownership audit. These are still GPUCC offsets only.
        {"cx_hw_ctrl", 0x953c},
        {"gx_gdscr", 0x905c},
        {"ahb_clk", 0x911c},
        {"cxo_clk", 0x9144},
        {"hub_cx_clk", 0x9148},
        {"smmu_hlos1_clk", 0x7000},
        {"memnoc_gfx_clk", 0x9150},
        {"cx_bcr", 0x9104},
        {"gmu_bcr", 0x9314},
        {"gx_bcr", 0x9058},
        {"freq_limiter_bcr", 0x9538},
    };
    IOLog("yudi-gmu: session stage=1 GPUCC base=0x%llx mapped; read-only; no GMU/SMMU data access\n", kGpuCcBase);
    for (const Register &reg : registers) {
        const uint32_t value = cc.words[reg.offset >> 2];
        IOLog("yudi-gmu: cc+0x%04x %s=0x%08x\n", reg.offset, reg.name, value);
    }
    IOLog("yudi-gmu: stage=1 complete; GMU/SMMU untouched, no reset/firmware access\n");
    cc.map->release();
    return KERN_SUCCESS;
}
