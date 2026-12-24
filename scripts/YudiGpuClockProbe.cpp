// SPDX-License-Identifier: BSD-2-Clause-Patent
// Gated yudi GPU clock experiments. Stage 1 powers CX through the verified
// sequence and only reads GPUCC clocks. Stage 2 additionally enables only AHB
// and HLOS1 SMMU votes. Stage 3 adds a read-only GCC/GPLL0 parent and GPU
// PLL0/1 snapshot. Stage 4 runs the bounded A1 GPLL0_DIV/GMU/HUB/AHB
// transaction and rolls it back. Stage 5 performs one bounded AHB write/read
// trace. Stage 6 changes only CX GDSCR CLK_DIS_WAIT[15:12] to 8 before CX
// enable, repeats that trace, then restores the original field after collapse.
// Stage 7 only screens existing clocks and reads five GPU/GMU words from two
// read-only 4KiB pages. Stage 8 repeats only GBIF_HALT/ACK seven times over
// 100ms from one read-only GPU page, with no GMU mapping. Stage 9 reuses the
// same prerequisite screen and dumps the fixed 27-entry GPUCC/GCC route table
// read-only. Stage 10 measured eight fixed GPUCC sources through the GCC
// counter but missed the parent GCC debug CBCR and used the wrong postdiv
// encoding; its restore check tripped on live CLK_OFF bit31. Stage 11 is
// measurement-chain v2: GCC debug CBCR 0x72008 and postdiv 0x72004 are
// configured too, postdivs use the vendor (val-1) encoding, the count is read
// after CNT_EN clears, rates include both postdivs (x4), and CBCR restore
// checks compare only CBCR_ENA. Stage 12 is the single-variable HUB/AHB probe:
// it programs the gpu_cc_hub_clk_src 150 MHz row (0x93ec/0x93f0), measures the
// ahb tap before/after to see whether it leaves the parked 19.2 MHz CXO rate,
// then requests gpu_cc_ahb_clk bit0 0x911c with five bounded readbacks and
// restores every written register. Stage 13 is a read-only audit: the vendor
// reset/BCR addresses, every CX/hub CBCR, the hub/XO RCGs with both dividers,
// GDSCR/HW_CTRL and the HLOS1/GCC GPLL0 votes are read through separate
// read-only mappings, with no write of any kind. Stage 14 repeats the HUB/AHB
// sequence and samples that same audit after the five bit0 readbacks. Stage 15
// is the branch write probe: gpu_cc_freq_measure_clk 0x9008 (plain clk_branch2,
// BRANCH_HALT, XO domain, currently off) is the writability/CLK_OFF control;
// only if its bit0 holds are gpu_cc_memnoc_gfx 0x9150 and gpu_cc_ahb_clk 0x911c
// written, each with five bounded readbacks and an exact baseline restore.
// CLK_DIS bit22 is never set. Stage 16 programs the GMU RCG 200 MHz row
// (0x9318/0x931c, raw 2, source 6) and the XO-only row (0x9010/0x9014) and
// verifies them with the cx_gmu/cxo taps, then probes the 0x911c refusal with
// repeated 32-bit writes of bit0, restoring each baseline. The former 8-bit
// and 16-bit variants were removed after session B19D3C1E proved the 8-bit
// write hard-resets the SoC; GPUCC is accessed 32-bit only.
// Stage 16C keeps that register sequence unchanged but adds a per-step
// observer that logs and force-flushes (weak yudi_log_flush_wait) after every
// write group, so a SoC reset leaves the executing step in the durable log.
// Neither stage touches PLL/BCR/GDSC/GX.
// Stages 1-6 do not access GPU/GMU windows; no stage writes GPUCC PLL/BCR/GX
// or loads firmware/releases CM3 reset.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <kern/task.h>
#include <pexpert/pexpert.h>
#include <stdint.h>

#include "yudi-gpu/yudi_gpu_a1.h"
#include "yudi-gpu/yudi_gpu_access.h"
#include "yudi-gpu/yudi_gpu_ahb_variant.h"
#include "yudi-gpu/yudi_gpu_branch_probe.h"
#include "yudi-gpu/yudi_gpu_clock.h"
#include "yudi-gpu/yudi_cx_lease.h"
#include "yudi_rsc_runtime.h"
#include "yudi-gpu/yudi_gpu_hub_ahb.h"
#include "yudi-gpu/yudi_gpu_hub_audit.h"
#include "yudi-gpu/yudi_gpu_measure.h"
#include "yudi-gpu/yudi_gpu_rcg_probe.h"
#include "yudi-gpu/yudi_gmu_audit.h"
#include "yudi-gpu/yudi_gmu_load.h"
#include "yudi-gpu/yudi_gmu_memory.h"
#include "yudi-gpu/yudi_gmu_platform.h"
#include "yudi-gpu/yudi_gmu_prereq.h"
#include "yudi-gpu/yudi_icc.h"
#include "yudi-gpu/yudi_icc_sampler_xnu.h"
#include "yudi-gpu/yudi_icc_census_xnu.h"
#include "yudi-gpu/yudi_rsc_evidence.h"
#include "yudi-gpu/yudi_cmd_db.h"
#include "yudi-gpu/yudi_hfi.h"
#include "yudi-gpu/yudi_smmu_audit.h"
#include "yudi-gpu/yudi_smmu_context.h"
#include "yudi-gpu/yudi_smmu_memory_io.h"
#include "yudi-gpu/yudi_gmu31_smmu_ready.h"
#include "yudi-gpu/yudi_gmu31_prepare_ready.h"
#include "yudi-gpu/yudi_icc_release_provider.h"

extern "C" int yudi_icc_release_xnu_platform_read(
    YudiIccTopology *topology, const uint8_t **cmd_db, uint32_t *cmd_db_len);

// build/yudi-gpu-firmware: the hash-pinned GMU/SQE archive linked into this
// probe for the offline stage18 plan. It is never loaded into the GMU.
extern "C" const uint8_t native_adreno_firmware_image[];
extern "C" const uint64_t native_adreno_firmware_image_size;
extern "C" const uint8_t native_adreno_sqe_firmware_image[];
extern "C" const uint64_t native_adreno_sqe_firmware_image_size;
extern "C" const uint8_t native_adreno_zap_mdt_image[];
extern "C" const uint64_t native_adreno_zap_mdt_image_size;
extern "C" const uint8_t native_adreno_zap_b01_image[];
extern "C" const uint64_t native_adreno_zap_b01_image_size;

// scripts/YudiBootLog.cpp: the persistent window writer. Stage 16C calls it
// after every probe step so the last durable reason names the register access
// that reset the SoC. Weak so this archive still links without the log build.
extern "C" void yudi_log_flush_wait(const char *reason)
    __attribute__((weak_import));

namespace {
constexpr uint64_t kGpuCcBase = 0x03d90000;
constexpr uint64_t kGpuCcSize = 0xa000;
constexpr uint64_t kGmuWindowBase = 0x03d68000;
constexpr uint64_t kGmuWindowSize = 0x37000;
constexpr uint64_t kGpuWindowBase = 0x03d00000;
constexpr uint64_t kGpuWindowSize = 0x40000;
constexpr uint64_t kCxMiscBase = 0x03d9e000;
constexpr uint64_t kCxMiscSize = 0x1000;
constexpr uint64_t kRscBase = 0x17a20000;
constexpr uint64_t kRscSize = 0x10000;
constexpr uint64_t kGccBase = 0x00100000;
constexpr uint64_t kGccSize = 0x1f4200;

struct Mapping {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *words = nullptr;
    bool mapWindow(uint64_t base, uint64_t size, bool read_only)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
        if (!memory) return false;
        map = memory->map(kIOMapAnywhere | kIOMapInhibitCache |
                          (read_only ? kIOMapReadOnly : 0));
        memory->release();
        if (!map) return false;
        words = reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress());
        if (!words) { map->release(); map = nullptr; }
        return words != nullptr;
    }
    uint32_t read(uint32_t offset) const { return words[offset >> 2]; }
    void write(uint32_t offset, uint32_t value)
    {
        words[offset >> 2] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    uint64_t read64(uint32_t offset) const
    {
        return *reinterpret_cast<volatile uint64_t *>(
            reinterpret_cast<uintptr_t>(words) + offset);
    }
    void write64(uint32_t offset, uint64_t value)
    {
        *reinterpret_cast<volatile uint64_t *>(
            reinterpret_cast<uintptr_t>(words) + offset) = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
};

uint32_t readMmio(void *ctx, uint32_t offset) { return static_cast<Mapping *>(ctx)->read(offset); }
void writeMmio(void *ctx, uint32_t offset, uint32_t value) { static_cast<Mapping *>(ctx)->write(offset, value); }
void delayMmio(void *, uint32_t us) { IODelay(us); }

/* Stage 12 tap measurement: reuse the host-tested measurement module with the
 * fixed ahb source (index 1). A zero rate is a valid observation (no_edges or
 * clock_off), so only a real measurement error is reported as a failure. */
struct HubAhbMeasureContext {
    YudiMmio *gpucc;
    YudiMmio *gcc;
};

int measureAhbTap(void *ctx, unsigned source, uint64_t *hz)
{
    HubAhbMeasureContext *c = static_cast<HubAhbMeasureContext *>(ctx);
    YudiGpuMeasureResult m = {};
    int rc = yudi_gpu_measure_run(c->gpucc, c->gcc, source, &m);
    if (rc)
        return rc;
    *hz = m.rate_hz;
    return 0;
}

/* Stage 14 failure-point audit: read-only over the separate read-only
 * mappings, invoked by the hub/AHB sequence after the five bit0 readbacks. */
struct HubAuditContext {
    YudiMmio *gpucc;
    YudiMmio *gcc;
};

void observeHubAudit(void *ctx, const YudiHubAhbResult *partial)
{
    HubAuditContext *c = static_cast<HubAuditContext *>(ctx);
    IOLog("yudi-gpuclk: hubaudit14 at refusal held=%d write=%08x\n",
          partial->ahb_held, partial->branch_write_value);
    for (unsigned i = 0; i < yudi_gpu_hub_audit_count(); ++i) {
        uint32_t value = 0;
        int read_rc = yudi_gpu_hub_audit_read(i, c->gpucc, c->gcc, &value);
        IOLog("yudi-gpuclk: hubaudit14[%u] %s window=%u offset=%05x rc=%d "
              "value=%08x\n",
              i, yudi_gpu_hub_audit_name(i),
              (unsigned)yudi_gpu_hub_audit_window(i),
              yudi_gpu_hub_audit_offset(i), read_rc, value);
    }
}

struct A1ObserverContext {
    Mapping *cc;
    Mapping *gcc;
};

void observeA1(void *ctx, unsigned phase)
{
    A1ObserverContext *o = static_cast<A1ObserverContext *>(ctx);
    IOLog("yudi-gpuclk: a1 obs phase=%u gcc62000=%08x gmu=%08x/%08x "
          "hub=%08x/%08x ahb=%08x\n", phase, o->gcc->read(0x62000),
          o->cc->read(0x9318), o->cc->read(0x931c),
          o->cc->read(0x93ec), o->cc->read(0x93f0),
          o->cc->read(0x911c));
}

/* Stage 16C: stage16 reset the SoC before the cpp could print anything, because
 * IOLog only reaches the persistent window on YudiLog's 5 s tick. Every probe
 * step is therefore logged and then force-flushed; the last reason in the
 * record names the write group that was executing when the reset happened.
 * Reasons stay within the 24-byte header field. */
static const char *const kRcgSteps[] = {
    "rcg16c-enter",          "rcg16c-baseline",
    "rcg16c-gmu-root",       "rcg16c-gmu-cfg",
    "rcg16c-gmu-programmed", "rcg16c-gmu-measured",
    "rcg16c-xo-root",        "rcg16c-xo-cfg",
    "rcg16c-xo-programmed",  "rcg16c-xo-measured",
    "rcg16c-before-restore", "rcg16c-restored",
};
static const char *const kAhbSteps[] = {
    "ahb16c-enter",         "ahb16c-baseline",
    "ahb16c-repeat-before", "ahb16c-repeat-after",
    "ahb16c-restored",
};

const char *stepName(const char *const *names, unsigned count, unsigned step)
{
    return step < count ? names[step] : "16c-unknown";
}

void flushStep(const char *name)
{
    if (yudi_log_flush_wait)
        yudi_log_flush_wait(name);
}

void observeRcgStep(void *, unsigned step, const YudiRcgProbeResult *partial)
{
    const char *name = stepName(kRcgSteps,
                                sizeof(kRcgSteps) / sizeof(kRcgSteps[0]),
                                step);
    IOLog("yudi-gpuclk: %s step=%u gmu=%08x/%08x xo=%08x/%08x "
          "taps=%llu/%llu/%llu/%llu\n", name, step,
          partial->gmu.cmd_before, partial->gmu.cfg_before,
          partial->xo.cmd_before, partial->xo.cfg_before,
          (unsigned long long)partial->cxo_before_hz,
          (unsigned long long)partial->cx_gmu_before_hz,
          (unsigned long long)partial->cx_gmu_after_hz,
          (unsigned long long)partial->cxo_after_hz);
    flushStep(name);
}

void observeAhbStep(void *, unsigned step, const YudiAhbVariantResult *partial)
{
    const char *name = stepName(kAhbSteps,
                                sizeof(kAhbSteps) / sizeof(kAhbSteps[0]),
                                step);
    IOLog("yudi-gpuclk: %s step=%u raw=%08x writes=%u first=%08x "
          "restored=%d\n", name, step,
          partial->raw, partial->write_count, partial->first_after_write,
          partial->restored);
    flushStep(name);
}

YudiMmio ops(Mapping *m)
{
    YudiMmio io = {};
    io.read = readMmio; io.write = writeMmio; io.udelay = delayMmio; io.ctx = m;
    return io;
}

/* Stage 16D: the AHB probe is 32-bit only; the former narrow callback table
 * is gone because an 8-bit write to 0x911c hard-resets the SoC. */
struct AccessPage {
    Mapping *map;
    uint32_t full_window_bias;
};

uint32_t readAccessPage(void *ctx, uint32_t offset)
{
    AccessPage *p = static_cast<AccessPage *>(ctx);
    uint32_t local = 0;
    if (yudi_gpu_access_page_offset(offset, p->full_window_bias, &local))
        return 0xffffffffu;
    return p->map->read(local);
}

struct Register { const char *name; uint32_t offset; };
static const Register kClocks[] = {
    {"cx_gmu", 0x913c}, {"cxo", 0x9144}, {"hub_cx", 0x9148},
    {"hub_aon", 0x93e8}, {"ahb", 0x911c}, {"memnoc_gfx", 0x9150},
    {"smmu_hlos1", 0x7000}, {"gx_gmu", 0x90bc},
    {"gmu_rcg_cmd", 0x9318}, {"gmu_rcg_cfg", 0x931c},
    {"hub_rcg_cmd", 0x93ec}, {"hub_rcg_cfg", 0x93f0},
    {"hub_cx_div", 0x942c},
    {"xo_rcg_cmd", 0x9010}, {"xo_rcg_cfg", 0x9014},
};
/* Read-only follow-up to the AHB investigation: FAST_HUB_BCR was not in the
 * earlier 19-register snapshot; CRC_AHB shares the HUB AHB divider and CX_APB
 * is a nearby control-plane branch. These reads do not change reset/votes. */
static const Register kHubAudit[] = {
    {"fast_hub_bcr", 0x93e4},
    {"crc_ahb", 0x9120},
    {"cx_apb", 0x912c},
};

/* Stage 18: offline GMU memory/SMMU dry-run. Runs before any RSC vote, CX
 * enable or window mapping. The physical addresses below are synthetic
 * placeholders for the caller-owned backing pages and table pool; the plan
 * shape, firmware parsing and native-4K tables are real. No SMMU register is
 * read or written, and no context bank/ASID is chosen. */
constexpr unsigned kDryRunTablePages = 32;
constexpr uint32_t kDryRunBackingBase = 0x80000000u;
constexpr uint32_t kDryRunBackingLimit = 0x80100000u;
constexpr uint64_t kDryRunTablePhysical = 0x90000000ull;

int readSmmuAudit(void *cookie, size_t offset, uint32_t *value)
{
    Mapping *map = static_cast<Mapping *>(cookie);
    if (!map || !map->words || (offset & 3u) ||
        offset >= YUDI_SMMU_WINDOW_BYTES)
        return -1;
    *value = map->read(static_cast<uint32_t>(offset));
    return 0;
}

void logSmmu19(const YudiSmmuAudit &a)
{
    IOLog("yudi-gpuclk: smmu19 id0=%08x id1=%08x id2=%08x smr=%u cb=%u "
          "sid_bits=%u exids=%u s1=%u sms=%u cttw=%u pgshift=%u numpage=%u "
          "cb_base=%llx ias=%u oas=%u 4k=%u reads=%u\n",
          a.geometry.id0, a.geometry.id1, a.geometry.id2,
          a.geometry.smr_count, a.geometry.cb_count, a.geometry.sid_bits,
          a.geometry.exids, a.geometry.s1_translation,
          a.geometry.stream_matching, a.geometry.cttw,
          a.geometry.page_shift, a.geometry.numpage,
          (unsigned long long)a.geometry.cb_base, a.geometry.input_bits,
          a.geometry.output_bits, a.geometry.format_4k, a.reads);
    IOLog("yudi-gpuclk: smmu19 global scr0=%08x gfsr=%08x synr0=%08x "
          "synr1=%08x tlbgs=%08x fault=%u policy_ok=%u\n",
          a.scr0, a.sgfsr, a.sgfsynr0, a.sgfsynr1, a.tlbgstatus,
          a.global_fault, a.global_policy_ok);
    IOLog("yudi-gpuclk: smmu19 summary routes=%zu target_overlaps=%u "
          "target_exact=%u available_slots=%u banks=%zu available_banks=%u "
          "occupied=%u enabled=%u faulted=%u\n",
          a.route_count, a.target_overlaps, a.target_exact,
          a.available_slots, a.bank_count, a.available_banks,
          a.occupied_banks, a.enabled_banks, a.faulted_banks);
    for (unsigned i = 0; i < a.route_count; ++i) {
        const YudiSmmuRoute *r = &a.routes[i];
        if (!r->valid && !r->faulted) continue;
        IOLog("yudi-gpuclk: smmu19 route[%u] smr=%08x s2cr=%08x sid=%04x "
              "mask=%04x valid=%u faulted=%u cb=%u target=%d overlap=%u\n",
              i, r->smr, r->s2cr, r->sid, r->mask, r->valid, r->faulted,
              r->cb, r->target_index == YUDI_SMMU_TARGET_ROUTES
                         ? -1 : (int)r->target_index,
              r->target_overlap);
    }
    for (unsigned i = 0; i < a.bank_count; ++i) {
        const YudiSmmuBank *b = &a.banks[i];
        if (!b->cbar && !b->cba2r && !b->sctlr && !b->actlr && !b->tcr &&
            !b->tcr2 && !b->mair0 && !b->fsr && !b->ttbr0_lo &&
            !b->ttbr0_hi && !b->ttbr1_lo && !b->ttbr1_hi)
            continue;
        IOLog("yudi-gpuclk: smmu19 cb[%u] s2=%u fdt=%u cbar=%08x cba2r=%08x "
              "sctlr=%08x actlr=%08x tcr=%08x tcr2=%08x mair0=%08x fsr=%08x "
              "ttbr0=%08x:%08x ttbr1=%08x:%08x far=%08x:%08x\n",
              i, b->stage2, b->fdt_eligible, b->cbar, b->cba2r, b->sctlr,
              b->actlr, b->tcr, b->tcr2, b->mair0, b->fsr,
              b->ttbr0_hi, b->ttbr0_lo, b->ttbr1_hi, b->ttbr1_lo,
              b->far_hi, b->far_lo);
    }
}

kern_return_t runStage20MemoryAudit(void)
{
    YudiSmmuMemoryIo memory = {};
    YudiGmuMemoryConfig config = {};
    YudiGmuMemoryPlan plan = {};
    static YudiGmuMemoryAuditPlan audit;
    static ArmSmmu4KAuditResult audit_result;

    /* Real ID2.OAS=36 from route19b; IOVA stays in the 32-bit GMU range. */
    int rc = yudi_smmu_memory_io_allocate(&memory, 36);
    IOLog("yudi-gpuclk: stage20 alloc rc=%d pa=%llx bytes=%llu\n", rc,
          (unsigned long long)memory.physical,
          (unsigned long long)memory.bytes);
    if (rc) {
        return KERN_FAILURE;
    }

    config.backing_base = memory.physical + YUDI_SMMU_TABLE_PAGES * 4096u;
    config.backing_limit = memory.physical + memory.bytes;
    config.table_physical = memory.physical;
    config.hfi_iova = 0x60100000u;
    config.log_iova = 0x60104000u;
    config.input_bits = 32;
    config.output_bits = 36;
    config.leaf_budget = 128;

    rc = yudi_gmu_memory_plan(native_adreno_firmware_image,
                              static_cast<size_t>(native_adreno_firmware_image_size),
                              &config,
                              static_cast<uint64_t *>(memory.mapping),
                              YUDI_SMMU_TABLE_PAGES, &plan);
    IOLog("yudi-gpuclk: stage20 plan rc=%d blocks=%zu leaves=%zu tables=%zu "
          "root=%llx backing_end=%llx\n", rc, plan.block_count,
          plan.leaf_pages, plan.table_pages,
          (unsigned long long)plan.root_physical,
          (unsigned long long)plan.backing_end);
    if (!rc) {
        ArmSmmu4KTableIo io = {&memory, yudi_smmu_memory_read_descriptor};
        rc = yudi_gmu_memory_audit_declared(
            &config, &plan, &io, YUDI_SMMU_TABLE_PAGES, 20000,
            &audit, &audit_result);
        IOLog("yudi-gpuclk: stage20 table audit rc=%d complete=%u "
              "table_pages=%zu leaf_pages=%zu descriptors=%zu phase=%u\n",
              rc, audit_result.complete, audit_result.lower.table_pages,
              audit_result.lower.leaf_pages,
              audit_result.lower.descriptor_reads, audit_result.phase);
        for (unsigned i = 0; i < plan.block_count; ++i) {
            const YudiGmuMemoryBlock *b = &plan.blocks[i];
            IOLog("yudi-gpuclk: stage20 block[%u] iova=%08x mapped=%x "
                  "pa=%llx region=%u\n", i, b->iova, b->mapped_bytes,
                  (unsigned long long)b->physical, b->region);
        }
    }
    yudi_smmu_memory_io_release(&memory);
    return rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
}

int readSmmuKit32(void *cookie, size_t offset, uint32_t *value)
{
    return readSmmuAudit(cookie, offset, value);
}

int readSmmuKit64(void *cookie, size_t offset, uint64_t *value)
{
    Mapping *map = static_cast<Mapping *>(cookie);
    if (!map || !map->words || !value || (offset & 7u) ||
        offset > YUDI_SMMU_WINDOW_BYTES - 8u)
        return -1;
    *value = map->read64(static_cast<uint32_t>(offset));
    return 0;
}

int writeSmmuKit32(void *cookie, size_t offset, uint32_t value)
{
    Mapping *map = static_cast<Mapping *>(cookie);
    if (!map || !map->words || (offset & 3u) ||
        offset >= YUDI_SMMU_WINDOW_BYTES)
        return -1;
    IOLog("yudi-gpuclk: smmu21 wr32[%05x]=%08x\n",
          static_cast<unsigned>(offset), value);
    flushStep("smmu21-wr32");
    map->write(static_cast<uint32_t>(offset), value);
    return 0;
}

int writeSmmuKit64(void *cookie, size_t offset, uint64_t value)
{
    Mapping *map = static_cast<Mapping *>(cookie);
    if (!map || !map->words || (offset & 7u) ||
        offset > YUDI_SMMU_WINDOW_BYTES - 8u)
        return -1;
    IOLog("yudi-gpuclk: smmu21 wr64[%05x]=%016llx\n",
          static_cast<unsigned>(offset), (unsigned long long)value);
    flushStep("smmu21-wr64");
    map->write64(static_cast<uint32_t>(offset), value);
    return 0;
}

int barrierSmmuKit(void *)
{
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

void delaySmmuContext(void *, unsigned us)
{
    IODelay(us);
}

void logSmmu21Step(void *, unsigned phase)
{
    IOLog("yudi-gpuclk: smmu21 step=%u\n", phase);
    flushStep("smmu21-step");
}

void logSmmu21Result(const YudiSmmuContextResult &r, int rc)
{
    IOLog("yudi-gpuclk: smmu21 rc=%d phase=%u bank=%u slot=%u asid=%u "
          "actlr=%08x/%08x/%08x enabled=%u attached=%u poisoned=%u "
          "retain=%u keep_cx=%u writes=%u polls=%u tlb=%u fsr=%08x\n",
          rc, r.phase, r.bank, r.slot, r.asid, r.actlr_before,
          r.actlr_after, r.actlr_delayed, r.context_enabled, r.attached,
          r.poisoned, r.retain_resources, r.keep_cx, r.program.writes,
          r.program.poll_reads, r.program.tlb_synchronized,
          r.program.fault_status);
    const ArmSmmu4KContextImage *v = &r.program.readback;
    IOLog("yudi-gpuclk: smmu21 readback cbar=%08x cba2r=%08x sctlr=%08x "
          "tcr=%08x tcr2=%08x mair0=%08x ttbr0=%llx ttbr1=%llx\n",
          v->cbar, v->cba2r, v->sctlr, v->tcr, v->tcr2, v->mair0,
          (unsigned long long)v->ttbr0, (unsigned long long)v->ttbr1);
}

struct Stage22Session {
    YudiSmmuMemoryIo memory = {};
    YudiGmuMemoryPlan plan = {};
    bool ready = false;
};

int readGmuTcm22(void *cookie, unsigned window, uint32_t reg, uint32_t *value)
{
    Mapping *gmu = static_cast<Mapping *>(cookie);
    uint32_t offset = 0;
    if (window != YUDI_GMU_WINDOW_GMU || !value ||
        yudi_gmu_load_tcm_offset(reg, &offset))
        return -1;
    *value = gmu->read(offset);
    return 0;
}

int writeGmuTcm22(void *cookie, unsigned window, uint32_t reg, uint32_t value)
{
    Mapping *gmu = static_cast<Mapping *>(cookie);
    uint32_t offset = 0;
    if (window != YUDI_GMU_WINDOW_GMU ||
        yudi_gmu_load_tcm_offset(reg, &offset))
        return -1;
    if (reg == YUDI_GMU_LOAD_ITCM_START ||
        reg == YUDI_GMU_LOAD_DTCM_START || (reg & 0xffu) == 0)
        IOLog("yudi-gpuclk: load22 tcm reg=%05x gmu+%05x value=%08x\n",
              reg, offset, value);
    flushStep("load22-tcm-wr");
    gmu->write(offset, value);
    return 0;
}

int cleanGmuBacking22(void *cookie, void *address, size_t bytes)
{
    return yudi_smmu_memory_publish_range(
        static_cast<YudiSmmuMemoryIo *>(cookie), address, bytes);
}

kern_return_t runStage21Context(YudiMmio *cc_io, bool *keep_cx,
                                Stage22Session *session = nullptr)
{
    Mapping smmu;
    Mapping gmu;
    /* These contain full 24-route/22-bank snapshots and the stream state.
     * Keep them off the probe thread stack; stage21 is one-shot. */
    static YudiSmmuAudit audit;
    static YudiGmuMemoryPlan plan;
    static YudiSmmuContextResult result;
    YudiSmmuMemoryIo memory = {};
    YudiGmuMemoryConfig config = {};
    ArmSmmu4KContextConfig context = {};
    ArmSmmu4KTableIo table_io = {};
    ArmSmmu4KIo raw = {};
    YudiSmmuContextIo io = {};
    uint32_t cm3_reset = 0, fw_init = 0, hfi_status = 0;
    unsigned slot = YUDI_SMMU_MAX_SMR;
    int rc = 0;

    /* SID5 must be silent before its faulted slot is changed. These are the
     * same read-only GMU registers qualified in stage17. */
    if (!gmu.mapWindow(kGmuWindowBase, kGmuWindowSize, true)) {
        IOLog("yudi-gpuclk: smmu21 gmu map failed; no SMMU write\n");
        return KERN_FAILURE;
    }
    YudiMmio gmu_io = ops(&gmu);
    uint32_t off = 0;
    if (yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                     YUDI_GMU_CM3_SYSRESET, &off) ||
        yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                     YUDI_GMU_CM3_FW_INIT_RESULT, &off)) {
        gmu.map->release();
        return KERN_FAILURE;
    }
    yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                 YUDI_GMU_CM3_SYSRESET, &off);
    cm3_reset = gmu_io.read(gmu_io.ctx, off);
    yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                 YUDI_GMU_CM3_FW_INIT_RESULT, &off);
    fw_init = gmu_io.read(gmu_io.ctx, off);
    if (yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                     YUDI_GMU_HFI_CTRL_STATUS, &off)) {
        gmu.map->release();
        return KERN_FAILURE;
    }
    hfi_status = gmu_io.read(gmu_io.ctx, off);
    gmu.map->release();
    rc = yudi_smmu_context_gmu_quiescent(cm3_reset, fw_init, hfi_status);
    IOLog("yudi-gpuclk: smmu21 gmu quiesce reset=%08x fw_init=%08x "
          "hfi=%08x rc=%d\n", cm3_reset, fw_init, hfi_status, rc);
    if (rc != ArmSmmu4KSuccess) return KERN_FAILURE;

    if (yudi_gpu_smmu_hlos1_enable(cc_io) < 0) {
        IOLog("yudi-gpuclk: smmu21 hlos1 failed; no SMMU write\n");
        return KERN_FAILURE;
    }
    if (!smmu.mapWindow(YUDI_SMMU_BASE, YUDI_SMMU_WINDOW_BYTES, false)) {
        IOLog("yudi-gpuclk: smmu21 map failed; no SMMU write\n");
        return KERN_FAILURE;
    }

    YudiSmmuAuditIo audit_io = {&smmu, readSmmuAudit};
    rc = yudi_smmu_audit_run(&audit_io, YUDI_SMMU_WINDOW_BYTES, &audit);
    IOLog("yudi-gpuclk: smmu21 audit rc=%d phase=%u available_slots=%u "
          "available_banks=%u\n", rc, audit.phase, audit.available_slots,
          audit.available_banks);
    if (rc) goto out;
    logSmmu19(audit);

    rc = yudi_smmu_context_select(&audit, YUDI_SMMU_GMU_BANK,
                                  YUDI_SMMU_GMU_SID,
                                  YUDI_SMMU_GMU_MASK, &slot);
    if (rc != ArmSmmu4KSuccess) {
        IOLog("yudi-gpuclk: smmu21 select rc=%d bank=%u; no SMMU write\n",
              rc, YUDI_SMMU_GMU_BANK);
        goto out;
    }
    rc = yudi_smmu_context_review_asid(&audit, YUDI_SMMU_GMU_ASID);
    if (rc != ArmSmmu4KSuccess) {
        IOLog("yudi-gpuclk: smmu21 asid review rc=%d asid=%u; no write\n",
              rc, YUDI_SMMU_GMU_ASID);
        goto out;
    }

    rc = yudi_smmu_memory_io_allocate(&memory, audit.geometry.output_bits);
    IOLog("yudi-gpuclk: smmu21 alloc rc=%d pa=%llx bytes=%llu\n", rc,
          (unsigned long long)memory.physical,
          (unsigned long long)memory.bytes);
    if (rc) goto out;

    config.backing_base = memory.physical + YUDI_SMMU_TABLE_PAGES * 4096u;
    config.backing_limit = memory.physical + memory.bytes;
    config.table_physical = memory.physical;
    config.hfi_iova = 0x60100000u;
    config.log_iova = 0x60104000u;
    config.input_bits = 32;
    config.output_bits = audit.geometry.output_bits;
    config.leaf_budget = 128;
    rc = yudi_gmu_memory_plan(native_adreno_firmware_image,
                              static_cast<size_t>(
                                  native_adreno_firmware_image_size),
                              &config,
                              static_cast<uint64_t *>(memory.mapping),
                              YUDI_SMMU_TABLE_PAGES, &plan);
    IOLog("yudi-gpuclk: smmu21 plan rc=%d blocks=%zu leaves=%zu tables=%zu "
          "root=%llx\n", rc, plan.block_count, plan.leaf_pages,
          plan.table_pages, (unsigned long long)plan.root_physical);
    if (rc) goto release;

    table_io.cookie = &memory;
    table_io.read_descriptor = yudi_smmu_memory_read_descriptor;
    static YudiGmuMemoryAuditPlan declared;
    static ArmSmmu4KAuditResult declared_result;
    rc = yudi_gmu_memory_audit_declared(&config, &plan, &table_io,
                                        YUDI_SMMU_TABLE_PAGES, 20000,
                                        &declared, &declared_result);
    IOLog("yudi-gpuclk: smmu21 declared rc=%d complete=%u descriptors=%zu\n",
          rc, declared_result.complete,
          declared_result.lower.descriptor_reads);
    if (rc) goto release;
    rc = yudi_smmu_memory_publish_tables(&memory, plan.table_pages);
    IOLog("yudi-gpuclk: smmu21 publish tables=%zu rc=%d\n",
          plan.table_pages, rc);
    if (rc) goto release;

    context.lower = &declared.config;
    context.lower_tables = &declared.result;
    context.asid = YUDI_SMMU_GMU_ASID;
    context.coherent_walk = 1;
    context.stall_on_fault = 0;
    context.continue_after_fault = 1;

    raw.cookie = &smmu;
    raw.register_bytes = YUDI_SMMU_WINDOW_BYTES;
    raw.read32 = readSmmuKit32;
    raw.read64 = readSmmuKit64;
    raw.write32 = writeSmmuKit32;
    raw.write64 = writeSmmuKit64;
    raw.barrier = barrierSmmuKit;
    rc = yudi_smmu_context_io_init(&io, &raw, logSmmu21Step, nullptr,
                                   delaySmmuContext);
    if (rc) goto release;

    IOLog("yudi-gpuclk: smmu21 BEFORE WRITE bank=%u slot=%u asid=%u "
          "sid=%u mask=%x actlr_reset=3 target_actlr=%x\n",
          YUDI_SMMU_GMU_BANK, slot, YUDI_SMMU_GMU_ASID,
          YUDI_SMMU_GMU_SID, YUDI_SMMU_GMU_MASK, YUDI_SMMU_GMU_ACTLR);
    flushStep("smmu21-before-write");
    rc = yudi_smmu_context_start(&io, &audit, YUDI_SMMU_GMU_BANK, slot,
                                 YUDI_SMMU_GMU_ASID, &context, 1000,
                                 &result);
    logSmmu21Result(result, rc);
    *keep_cx = result.keep_cx;
    if (session && rc == 0 && result.context_enabled && result.attached &&
        !result.poisoned && result.retain_resources) {
        session->memory = memory;
        session->plan = plan;
        session->ready = true;
        memory.descriptor = nullptr;
        memory.mapping = nullptr;
    } else if (session) {
        IOLog("yudi-gpuclk: load22 context not ready rc=%d enabled=%u "
              "attached=%u poisoned=%u; no firmware write\n", rc,
              result.context_enabled, result.attached, result.poisoned);
    }
    if (result.retain_resources && !(session && session->ready)) {
        /* The descriptor and its table/backing pages intentionally leak for
         * this boot. Releasing a possibly active or faulting DMA pool is not
         * recoverable; a later explicit teardown stage must own it. */
        IOLog("yudi-gpuclk: smmu21 resources retained pa=%llx bytes=%llu; "
              "memory descriptor not released\n",
              (unsigned long long)memory.physical,
              (unsigned long long)memory.bytes);
        memory.descriptor = nullptr;
        memory.mapping = nullptr;
    }

release:
    yudi_smmu_memory_io_release(&memory);
out:
    smmu.map->release();
    return rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t runStage22FirmwareLoad(YudiMmio *cc_io, bool *keep_cx,
                                     Stage22Session **session_out = nullptr,
                                     YudiGmuDevice **device_out = nullptr)
{
    static Stage22Session session;
    static YudiGmuDevice device;
    YudiGmuLoadIo load = {};
    YudiGmuOps ops = {};
    YudiGmuResult result = {};
    YudiGmuStatus status = YUDI_GMU_INVALID;
    Mapping gmu;

    kern_return_t kr = runStage21Context(cc_io, keep_cx, &session);
    if (kr != KERN_SUCCESS || !session.ready) {
        IOLog("yudi-gpuclk: load22 refused before firmware writes kr=%d "
              "ready=%d\n", kr, session.ready);
        return KERN_FAILURE;
    }

    /* Stock device->regmap maps the GMU resource into the GPU dword space. */
    if (!gmu.mapWindow(kGmuWindowBase, kGmuWindowSize, false)) {
        IOLog("yudi-gpuclk: load22 GMU map failed; context/resources remain "
              "retained and no payload was written\n");
        *keep_cx = true;
        return KERN_FAILURE;
    }

    load.plan = &session.plan;
    load.mapping = session.memory.mapping;
    load.physical = session.memory.physical;
    load.bytes = session.memory.bytes;
    load.cookie = &gmu;
    load.read32 = readGmuTcm22;
    load.write32 = writeGmuTcm22;
    load.clean_cookie = &session.memory;
    load.clean = cleanGmuBacking22;
    load.verify_tcm = 1;

    int publish_rc = yudi_smmu_memory_publish_backing(&session.memory);
    IOLog("yudi-gpuclk: load22 initial backing publish rc=%d pa=%llx "
          "bytes=%llu\n", publish_rc,
          (unsigned long long)session.memory.physical,
          (unsigned long long)session.memory.bytes);
    if (publish_rc) goto retain;

    ops.cookie = &load;
    ops.read32 = readGmuTcm22;
    ops.write32 = writeGmuTcm22;
    ops.barrier = barrierSmmuKit;
    ops.wait_us = delaySmmuContext;
    ops.prealloc_block = yudi_gmu_load_prealloc;
    ops.load_block = yudi_gmu_load_block;
    yudi_gmu_init(&device);

    IOLog("yudi-gpuclk: load22 BEFORE payloads firmware_bytes=%zu "
          "expected_prealloc=6 expected_payload=4/57032; CM3 remains reset\n",
          static_cast<size_t>(native_adreno_firmware_image_size));
    flushStep("load22-before-payloads");
    status = yudi_gmu_load_firmware(
        &device, &ops, native_adreno_firmware_image,
        static_cast<size_t>(native_adreno_firmware_image_size), &result);
    IOLog("yudi-gpuclk: load22 status=%d stage=%u poisoned=%u prepared=%u "
          "fw_loaded=%u prealloc=%u/%u ignored=%u payload=%u bytes=%zu\n",
          status, result.stage, device.poisoned, device.prepared,
          device.firmware_loaded, result.prealloc_requests,
          result.metadata_blocks, result.prealloc_ignored,
          result.loaded_blocks, result.loaded_bytes);
    IOLog("yudi-gpuclk: load22 io failure=%d addr=%08x dram_blocks=%u "
          "dram_bytes=%zu tcm_blocks=%u tcm_writes=%u readbacks=%u "
          "tcm_bytes=%zu last_reg=%08x last_value=%08x\n",
          load.last_failure, load.last_address, load.dram_blocks,
          load.dram_bytes, load.tcm_blocks, load.tcm_writes,
          load.tcm_readbacks, load.tcm_bytes, result.last_register,
          result.last_value);

retain:
    /* The active context and every reservation remain owned for this boot.
     * Do not release the descriptor, clear the route/ASID or collapse CX. */
    *keep_cx = true;
    IOLog("yudi-gpuclk: load22 resources retained pa=%llx bytes=%llu; "
          "no CM3 release/HFI/GX operation in the load path\n",
          (unsigned long long)session.memory.physical,
          (unsigned long long)session.memory.bytes);
    if (session_out) *session_out = &session;
    if (device_out) *device_out = &device;
    if (gmu.map) gmu.map->release();
    return status == YUDI_GMU_OK && device.firmware_loaded
               ? KERN_SUCCESS
               : KERN_FAILURE;
}

struct Stage23Mmio {
    Mapping *gmu;
    Mapping *gpu;
    Mapping *cx_misc;
};

int readPrepare23(void *cookie, unsigned window, uint32_t reg, uint32_t *value)
{
    Stage23Mmio *io = static_cast<Stage23Mmio *>(cookie);
    Mapping *mapping = nullptr;
    uint32_t offset = 0;
    if (!value) return -1;
    if (window == YUDI_GMU_WINDOW_GMU) mapping = io->gmu;
    else if (window == YUDI_GMU_WINDOW_GPU) mapping = io->gpu;
    else if (window == YUDI_GMU_WINDOW_CX_MISC) mapping = io->cx_misc;
    if (!mapping || yudi_gmu_platform_reg_offset(window, reg, &offset))
        return -1;
    *value = mapping->read(offset);
    return 0;
}

int writePrepare23(void *cookie, unsigned window, uint32_t reg, uint32_t value)
{
    Stage23Mmio *io = static_cast<Stage23Mmio *>(cookie);
    Mapping *mapping = nullptr;
    uint32_t offset = 0;
    if (window == YUDI_GMU_WINDOW_GMU) mapping = io->gmu;
    else if (window == YUDI_GMU_WINDOW_GPU) mapping = io->gpu;
    else if (window == YUDI_GMU_WINDOW_CX_MISC) mapping = io->cx_misc;
    /* The platform gate hard-rejects CM3_SYSRESET and HFI_CTRL_INIT. */
    if (!yudi_gmu_platform_prepare_write_allowed(window, reg) || !mapping ||
        yudi_gmu_platform_reg_offset(window, reg, &offset))
        return -1;
    IOLog("yudi-gpuclk: prepare23 wr window=%u reg=%05x offset=%05x "
          "value=%08x\n", window, reg, offset, value);
    flushStep("prepare23-mmio-wr");
    mapping->write(offset, value);
    return 0;
}

kern_return_t runStage23Prepare(YudiMmio *cc_io, bool *keep_cx,
                                Stage22Session **session_out = nullptr)
{
    Stage22Session *session = nullptr;
    YudiGmuDevice *device = nullptr;
    YudiGmuLoadIo load = {};
    YudiGmuOps ops = {};
    YudiGmuResult result = {};
    Stage23Mmio prepare_io = {};
    Mapping gmu, gpu, cx_misc, gcc;

    *keep_cx = true;
    kern_return_t kr = runStage22FirmwareLoad(cc_io, keep_cx, &session, &device);
    if (kr != KERN_SUCCESS || !session || !session->ready || !device) {
        IOLog("yudi-gpuclk: prepare23 refused after load kr=%d ready=%d\n",
              kr, session ? session->ready : 0);
        return KERN_FAILURE;
    }

    load.plan = &session->plan;
    load.mapping = session->memory.mapping;
    load.physical = session->memory.physical;
    load.bytes = session->memory.bytes;
    load.clean_cookie = &session->memory;
    load.clean = cleanGmuBacking22;
    int hfi_rc = yudi_gmu_load_prepare_hfi_log(&load);
    IOLog("yudi-gpuclk: prepare23 hfi/log init rc=%d hfi_iova=%08x "
          "log_iova=%08x; no QTBL write yet\n", hfi_rc,
          0x60100000u, 0x60104000u);
    if (hfi_rc) return KERN_FAILURE;

    if (!gmu.mapWindow(kGmuWindowBase, kGmuWindowSize, false) ||
        !gpu.mapWindow(kGpuWindowBase, kGpuWindowSize, false) ||
        !cx_misc.mapWindow(kCxMiscBase, kCxMiscSize, false)) {
        IOLog("yudi-gpuclk: prepare23 map failed gmu=%d gpu=%d cx_misc=%d; "
              "resources retained\n", gmu.words != nullptr,
              gpu.words != nullptr, cx_misc.words != nullptr);
        if (gmu.map) gmu.map->release();
        if (gpu.map) gpu.map->release();
        if (cx_misc.map) cx_misc.map->release();
        return KERN_FAILURE;
    }
    /* Read-only clock evidence only. No ICC vote, AOP/PDC request, RSC ucode
     * or DDR bandwidth value is synthesized here. */
    uint32_t gcc_memnoc = 0xffffffffu, gcc_snoc = 0xffffffffu;
    if (gcc.mapWindow(kGccBase, kGccSize, true)) {
        gcc_memnoc = gcc.read(0x81010);
        gcc_snoc = gcc.read(0x81018);
    }
    IOLog("yudi-gpuclk: prepare23 icc=unproven gpucc_memnoc=%08x "
          "gcc_memnoc=%08x gcc_snoc=%08x\n",
          cc_io->read(cc_io->ctx, 0x9150), gcc_memnoc, gcc_snoc);

    prepare_io.gmu = &gmu;
    prepare_io.gpu = &gpu;
    prepare_io.cx_misc = &cx_misc;
    ops.cookie = &prepare_io;
    ops.read32 = readPrepare23;
    ops.write32 = writePrepare23;
    ops.barrier = barrierSmmuKit;
    ops.wait_us = delaySmmuContext;
    YudiGmuConfig config = {};
    const YudiGmuMemoryBlock *hfi_block = nullptr;
    const YudiGmuMemoryBlock *log_block = nullptr;
    for (size_t i = 0; i < session->plan.block_count; ++i) {
        if (session->plan.blocks[i].region == YUDI_GMU_MEMORY_HFI)
            hfi_block = &session->plan.blocks[i];
        if (session->plan.blocks[i].region == YUDI_GMU_MEMORY_LOG)
            log_block = &session->plan.blocks[i];
    }
    if (!hfi_block || !log_block) {
        IOLog("yudi-gpuclk: prepare23 missing HFI/log plan block hfi=%d "
              "log=%d; resources retained\n", hfi_block != nullptr,
              log_block != nullptr);
        if (gmu.map) gmu.map->release();
        if (gpu.map) gpu.map->release();
        if (cx_misc.map) cx_misc.map->release();
        if (gcc.map) gcc.map->release();
        return KERN_FAILURE;
    }
    config.hfi_table_iova = hfi_block->iova;
    config.log_iova = log_block->iova;
    config.chipid = 0x07030002u;
    config.prerequisites_ready = 1; /* Local CX/GMU access proven by stage22. */
    config.poll_count = 100;

    IOLog("yudi-gpuclk: prepare23 BEFORE 16 writes; CM3_SYSRESET=1 required; "
          "HFI_CTRL_INIT and CM3 release forbidden; icc=unproven\n");
    flushStep("prepare23-before-writes");
    YudiGmuStatus status = yudi_gmu_prepare(device, &ops, &config, &result);
    IOLog("yudi-gpuclk: prepare23 status=%d stage=%u poisoned=%u prepared=%u "
          "readbacks=%u last_reg=%05x last_value=%08x\n",
          status, result.stage, device->poisoned, device->prepared,
          result.prepare_readbacks, result.last_register, result.last_value);
    uint32_t cm3_reset = 0xdeadbeef, hfi_init = 0xdeadbeef;
    uint32_t qtbl_addr = 0xdeadbeef, qtbl_info = 0xdeadbeef;
    uint32_t general8 = 0xdeadbeef, general9 = 0xdeadbeef;
    uint32_t general10 = 0xdeadbeef;
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_CM3_SYSRESET, &cm3_reset);
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_HFI_CTRL_INIT, &hfi_init);
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_HFI_QTBL_ADDR, &qtbl_addr);
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_HFI_QTBL_INFO, &qtbl_info);
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_GENERAL_8, &general8);
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_GENERAL_9, &general9);
    readPrepare23(&prepare_io, YUDI_GMU_WINDOW_GMU,
                  YUDI_GMU_GENERAL_10, &general10);
    IOLog("yudi-gpuclk: prepare23 postcheck cm3_sysreset=%08x "
          "hfi_ctrl_init=%08x qtbl_addr=%08x qtbl_info=%08x general8=%08x "
          "general9=%08x general10=%08x\n", cm3_reset, hfi_init,
          qtbl_addr, qtbl_info, general8, general9, general10);
    if (gmu.map) gmu.map->release();
    if (gpu.map) gpu.map->release();
    if (cx_misc.map) cx_misc.map->release();
    if (gcc.map) gcc.map->release();
    if (session_out) *session_out = session;
    return status == YUDI_GMU_OK && device->prepared && cm3_reset == 1 &&
                   hfi_init == 0
               ? KERN_SUCCESS
               : KERN_FAILURE;
}

struct Stage24Mmio {
    Mapping *pdc;
    Mapping *rscc;
    Mapping *gmu_ao;
};

int readPrereq24(void *cookie, unsigned index, unsigned window,
                 uint32_t offset, uint32_t *value)
{
    Stage24Mmio *io = static_cast<Stage24Mmio *>(cookie);
    Mapping *mapping = nullptr;
    uint32_t limit = 0;

    if (!value || index >= yudi_gmu_prereq_count()) return -1;
    if (window == YUDI_GMU_PREREQ_WINDOW_PDC) {
        mapping = io->pdc;
    } else if (window == YUDI_GMU_PREREQ_WINDOW_RSCC) {
        mapping = io->rscc;
    } else if (window == YUDI_GMU_PREREQ_WINDOW_GMU_AO) {
        mapping = io->gmu_ao;
    }
    limit = yudi_gmu_prereq_window_size(window);
    if (!mapping || !mapping->words || (offset & 3u) || offset >= limit)
        return -1;
    IOLog("yudi-gpuclk: prereq24 read[%u] %s window=%u offset=%05x\n",
          index, yudi_gmu_prereq_name(index), window, offset);
    flushStep("prereq24-read");
    *value = mapping->read(offset);
    return 0;
}

kern_return_t runStage24PrereqAudit(YudiMmio *cc_io)
{
    Mapping gcc, pdc, rscc, gmu;
    YudiMmio gcc_io = {};
    Stage24Mmio raw = {&pdc, &rscc, &gmu};
    YudiGmuPrereqIo io = {&raw, readPrereq24};
    YudiGmuPrereqResult result = {};
    uint32_t missing = 0;
    int prereq_rc = 0;
    int audit_rc = -1;

    if (!gcc.mapWindow(kGccBase, kGccSize, true)) {
        IOLog("yudi-gpuclk: prereq24 GCC map failed; no PDC/RSC/AO read\n");
        return KERN_FAILURE;
    }
    gcc_io.read = readMmio;
    gcc_io.ctx = &gcc;
    prereq_rc = yudi_gpu_access_prerequisites(cc_io, &gcc_io, &missing);
    IOLog("yudi-gpuclk: prereq24 clock screen rc=%d missing=%08x; "
          "AHB vote not changed, ICC unproven\n", prereq_rc, missing);
    gcc.map->release();
    if (prereq_rc || missing) return KERN_FAILURE;

    const bool pdc_ok = pdc.mapWindow(
        yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_PDC),
        yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_PDC), true);
    const bool rscc_ok = rscc.mapWindow(
        yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_RSCC),
        yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_RSCC), true);
    const bool gmu_ok = gmu.mapWindow(
        yudi_gmu_prereq_window_base(YUDI_GMU_PREREQ_WINDOW_GMU_AO),
        yudi_gmu_prereq_window_size(YUDI_GMU_PREREQ_WINDOW_GMU_AO), true);
    IOLog("yudi-gpuclk: prereq24 maps pdc=%d rscc=%d gmu_ao=%d; "
          "all entries read-only\n", pdc_ok, rscc_ok, gmu_ok);
    flushStep("prereq24-before-reads");
    audit_rc = yudi_gmu_prereq_run(&io, &result);
    for (unsigned i = 0; i < yudi_gmu_prereq_count(); ++i) {
        const bool valid = (result.valid_mask >> i) & 1ull;
        IOLog("yudi-gpuclk: prereq24[%u] %s off=%05x valid=%u value=%08x\n",
              i, yudi_gmu_prereq_name(i), yudi_gmu_prereq_offset(i),
              valid, valid ? result.values[i] : 0xffffffffu);
    }
    IOLog("yudi-gpuclk: prereq24 summary rc=%d reads=%u failures=%u "
          "pdc_stock_match=%u rsc_config_match=%u rsc_ucode_match=%u "
          "ready_for_cm3=0 ready_for_hfi=0 direct_aop_mailbox_accessed=0 "
          "icc_voted=0 (common CX/RSC path excluded); "
          "stock loads PDC/RSC after CM3 release, not before\n",
          audit_rc, result.reads, result.failures, result.pdc_stock_match,
          result.rsc_config_match, result.rsc_ucode_match);
    if (pdc.map) pdc.map->release();
    if (rscc.map) rscc.map->release();
    if (gmu.map) gmu.map->release();
    return audit_rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t runStage25IccAudit()
{
    Mapping db_map, rsc_map, gem_map, gcc_map, gpucc_map;
    const bool db_ok = db_map.mapWindow(YUDI_ICC_CMD_DB_BASE,
                                        YUDI_ICC_CMD_DB_SIZE, true);
    const bool rsc_ok = rsc_map.mapWindow(0x17a20000, 0x10000, true);
    const bool gem_ok = gem_map.mapWindow(YUDI_ICC_GEM_NOC_BASE,
                                          YUDI_ICC_GEM_NOC_SIZE, true);
    const bool gcc_ok = gcc_map.mapWindow(kGccBase, kGccSize, true);
    const bool gpucc_ok = gpucc_map.mapWindow(kGpuCcBase, kGpuCcSize, true);
    IOLog("yudi-gpuclk: icc25 maps cmd_db=%d rsc=%d gem_noc=%d gcc=%d "
          "gpucc=%d mc_virt=virtual-no-reg; read-only, no CX/AHB vote/RPMh\n",
          db_ok, rsc_ok, gem_ok, gcc_ok, gpucc_ok);
    if (!db_ok || !rsc_ok || !gem_ok || !gcc_ok || !gpucc_ok) {
        if (db_map.map) db_map.map->release();
        if (rsc_map.map) rsc_map.map->release();
        if (gem_map.map) gem_map.map->release();
        if (gcc_map.map) gcc_map.map->release();
        if (gpucc_map.map) gpucc_map.map->release();
        return KERN_FAILURE;
    }

    YudiMmio gpucc_ro = {}, gcc_ro = {};
    gpucc_ro.read = readMmio; gpucc_ro.ctx = &gpucc_map;
    gcc_ro.read = readMmio; gcc_ro.ctx = &gcc_map;
    uint32_t clock_missing = 0;
    int clock_rc = yudi_gpu_access_prerequisites(&gpucc_ro, &gcc_ro,
                                                 &clock_missing);
    IOLog("yudi-gpuclk: icc25 clock screen rc=%d missing=%08x; "
          "gem QoS reads gated by missing=0; TCS0-2 are candidate active "
          "slots, qcom,tcs-config not parsed here\n", clock_rc, clock_missing);

    YudiCmdDb db = {};
    const void *db_bytes = reinterpret_cast<const void *>(
        const_cast<uint32_t *>(db_map.words));
    int db_rc = yudi_cmd_db_init(&db, db_bytes, YUDI_ICC_CMD_DB_SIZE);
    YudiIccPath path = {};
    int path_rc = yudi_icc_path_init(&path, 0, YUDI_ICC_DEFAULT_IB_KBPS);
    int bind_rc = 0;
    unsigned bound_count = 0;
    YudiIccBindResult bind_results[YUDI_ICC_BCM_COUNT] = {};
    for (unsigned i = 0; i < YUDI_ICC_BCM_COUNT; ++i) {
        int rc = YUDI_ICC_BIND_LOOKUP;
        if (db_rc) {
            bind_results[i].lookup_rc = bind_results[i].bind_rc = db_rc;
        } else {
            rc = yudi_icc_bind_one(&path, &db, i, &bind_results[i]);
        }
        if (rc && !bind_rc) bind_rc = rc;
        if (!rc) ++bound_count;
    }
    int vote_rc = bind_rc ? -1 : yudi_icc_calculate_contributions(&path);
    IOLog("yudi-gpuclk: icc25b path gpu_icc=<%x %x> <%x %x> avg=%u peak=%u "
          "db_rc=%d first_bind=%d bound=%u/3 vote=%d; one path through "
          "qns_llcc; no QoS write\n",
          path.src_phandle, path.src_endpoint, path.dst_phandle,
          path.dst_endpoint, path.avg_kbps, path.peak_kbps,
          db_rc, bind_rc, bound_count, vote_rc);
    for (unsigned i = 0; i < YUDI_ICC_BCM_COUNT; ++i) {
        const YudiIccBcm &b = path.bcms[i];
        const YudiIccBindResult &br = bind_results[i];
        IOLog("yudi-gpuclk: icc25b bind[%u] %s lookup_rc=%d bind_rc=%d "
              "slave=%u actual_addr=%05x aux_len=%u name_raw="
              "%02x%02x%02x%02x name_match=%u addr_match=%u aux_ok=%u "
              "valid=%u\n",
              i, b.name ? b.name : "?", br.lookup_rc, br.bind_rc,
              br.entry.slave, br.entry.address, br.entry.aux_bytes,
              static_cast<unsigned char>(br.entry.name[0]),
              static_cast<unsigned char>(br.entry.name[1]),
              static_cast<unsigned char>(br.entry.name[2]),
              static_cast<unsigned char>(br.entry.name[3]),
              br.name_match, br.address_match, br.aux_ok, b.valid);
        if (br.aux_ok) {
            const uint8_t *a = br.entry.aux;
            IOLog("yudi-gpuclk: icc25b aux[%u] "
                  "%02x%02x%02x%02x%02x%02x%02x%02x\n",
                  i, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        }
        if (b.valid) {
            IOLog("yudi-gpuclk: icc25b bcm[%u] %s expected_addr=%05x "
                  "node=%u geometry=%ux%u unit=%u width=%u vcd=%u "
                  "enable_mask=%x contrib_x=%u contrib_y=%u data=%08x\n",
                  i, b.name ? b.name : "?", b.address, b.node_id,
                  b.channels, b.buswidth, b.unit, b.width, b.vcd,
                  b.enable_mask, b.vote_x, b.vote_y,
                  yudi_icc_bcm_data(b.vote_x, b.vote_y, 1, 1));
        } else {
            IOLog("yudi-gpuclk: icc25b bcm[%u] %s valid=0; "
                  "unit/width/vcd/contributions/data unavailable\n",
                  i, b.name ? b.name : "?");
        }
    }

    YudiMmio rsc_io = {};
    rsc_io.read = readMmio;
    rsc_io.udelay = delayMmio;
    rsc_io.ctx = &rsc_map;
    for (unsigned tcs = 0; tcs < 3; ++tcs) {
        YudiIccTcsSnapshot s = {};
        int snap_rc = yudi_icc_read_tcs_snapshot(&rsc_io, tcs, &s);
        IOLog("yudi-gpuclk: icc25 tcs%u rc=%d control=%08x status=%08x "
              "enabled=%08x wait=%08x irq_status=%08x\n",
              tcs, snap_rc, s.control, s.status, s.enabled, s.wait_mask,
              s.irq_status);
        for (unsigned cmd = 0; cmd < YUDI_ICC_MAX_CMDS; ++cmd) {
            if (s.cmd_status[cmd] || (s.enabled & (1u << cmd)))
                IOLog("yudi-gpuclk: icc25 tcs%u cmd%u msgid=%08x "
                      "addr=%08x data=%08x status=%08x "
                      "(stale_or_active_unknown=1)\n",
                      tcs, cmd, s.cmd_msgid[cmd], s.cmd_addr[cmd],
                      s.cmd_data[cmd], s.cmd_status[cmd]);
        }
    }

    const uint32_t qos_ports[] = {0x20008, 0x60008};
    const bool qos_readable = clock_rc == 0 && clock_missing == 0;
    IOLog("yudi-gpuclk: icc25 qos_readable=%d\n", qos_readable);
    if (qos_readable) {
        for (unsigned i = 0; i < 2; ++i) {
            const uint32_t value = gem_map.read(qos_ports[i]);
            IOLog("yudi-gpuclk: icc25 gpu_qos port%u off=%05x mainctl=%08x "
                  "prio=%u urg_fwd=%u prio_fwd_disable=%u\n",
                  i, qos_ports[i], value, (value >> 4) & 7u,
                  (value >> 3) & 1u, (value >> 24) & 1u);
        }
    }
    IOLog("yudi-gpuclk: icc25 gem_noc/QoS and RSC snapshots complete; "
          "mc_virt has no MMIO; aggregate_unknown=1 absolute_commit_allowed=0 rpmh_writes=0 "
          "ddr_commit=0 cm3_release=0 hfi_init=0\n");
    db_map.map->release();
    rsc_map.map->release();
    gem_map.map->release();
    gcc_map.map->release();
    gpucc_map.map->release();
    return (db_rc || path_rc || bind_rc || vote_rc) ? KERN_FAILURE : KERN_SUCCESS;
}

kern_return_t runStage28AuxAndTcsSeries()
{
    static const char *const kAuxNames[] = {
        "CE0", "MM0", "MM1", "QUP0", "QUP1", "QUP2",
        "SH1", "SN0", "SN1", "SN2"
    };
    Mapping db_map, rsc_map;
    const bool db_ok = db_map.mapWindow(YUDI_ICC_CMD_DB_BASE,
                                        YUDI_ICC_CMD_DB_SIZE, true);
    const bool rsc_ok = rsc_map.mapWindow(YUDI_ICC_APPS_RSC_BASE,
                                          YUDI_ICC_APPS_RSC_SIZE, true);
    IOLog("yudi-gpuclk: rsc28 maps cmd_db=%d rsc=%d; aux + ACTIVE TCS0-2 "
          "read-only series; no TCS write/cleanup/trigger\n", db_ok, rsc_ok);
    if (!db_ok || !rsc_ok) {
        if (db_map.map) db_map.map->release();
        if (rsc_map.map) rsc_map.map->release();
        return KERN_FAILURE;
    }

    YudiCmdDb db = {};
    const void *db_bytes = reinterpret_cast<const void *>(
        const_cast<uint32_t *>(db_map.words));
    const int db_rc = yudi_cmd_db_init(&db, db_bytes, YUDI_ICC_CMD_DB_SIZE);
    unsigned aux_ok_count = 0;
    for (unsigned i = 0; i < sizeof(kAuxNames) / sizeof(kAuxNames[0]); ++i) {
        YudiCmdDbEntry entry = {};
        YudiIccBcmAux aux = {};
        int lookup_rc = -1, decode_rc = -1;
        uint32_t address = 0;
        if (!db_rc) {
            lookup_rc = yudi_cmd_db_lookup(&db, kAuxNames[i], &entry);
            address = entry.address;
            if (!lookup_rc)
                decode_rc = yudi_icc_bcm_aux_decode(entry.aux, entry.aux_bytes, &aux);
        }
        if (!decode_rc) ++aux_ok_count;
        IOLog("yudi-gpuclk: rsc28 aux[%u] %s db_rc=%d lookup_rc=%d "
              "decode_rc=%d slave=%u addr=%05x len=%u unit=%u width=%u "
              "vcd=%u reserved=%u raw=",
              i, kAuxNames[i], db_rc, lookup_rc, decode_rc,
              entry.slave, address, entry.aux_bytes, aux.unit, aux.width,
              aux.vcd, aux.reserved);
        if (entry.aux && entry.aux_bytes == 8) {
            const uint8_t *a = entry.aux;
            IOLog("%02x%02x%02x%02x%02x%02x%02x%02x\n",
                  a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        } else {
            IOLog("unavailable\n");
        }
    }
    IOLog("yudi-gpuclk: rsc28 aux summary ok=%u/10 db_rc=%d; "
          "raw geometry is not a vote or aggregate\n", aux_ok_count, db_rc);

    YudiMmio io = {};
    io.read = readMmio;
    io.udelay = delayMmio;
    io.ctx = &rsc_map;
    YudiIccTcsSnapshot previous[3] = {};
    unsigned previous_valid[3] = {};
    unsigned read_failures = 0, cmd_changes = 0, control_changes = 0, nonzero_words = 0;
    for (unsigned sample = 0; sample < 12; ++sample) {
        unsigned sample_cmd_changes = 0, sample_control_changes = 0;
        unsigned sample_nonzero = 0, sample_read_failures = 0;
        for (unsigned tcs = 0; tcs < 3; ++tcs) {
            YudiIccTcsSnapshot current = {};
            if (yudi_icc_read_tcs_snapshot_n(&io, tcs, &current)) {
                ++read_failures;
                ++sample_read_failures;
                continue;
            }
            const bool control_changed = previous_valid[tcs] &&
                (previous[tcs].control != current.control ||
                 previous[tcs].status != current.status ||
                 previous[tcs].wait_mask != current.wait_mask ||
                 previous[tcs].irq_status != current.irq_status);
            if (control_changed) {
                ++control_changes;
                ++sample_control_changes;
            }
            if (sample == 0 || control_changed) {
                IOLog("yudi-gpuclk: rsc28 tcs-state sample=%u tcs=%u control=%08x "
                      "status=%08x enabled=%08x wait=%08x irq=%08x changed=%u\n",
                      sample, tcs, current.control, current.status,
                      current.enabled, current.wait_mask, current.irq_status,
                      control_changed);
            }
            for (unsigned slot = 0; slot < YUDI_ICC_MAX_CMDS; ++slot) {
                const bool nonzero = current.cmd_msgid[slot] ||
                                     current.cmd_addr[slot] ||
                                     current.cmd_data[slot] ||
                                     current.cmd_status[slot] ||
                                     (current.enabled & (1u << slot));
                if (nonzero) {
                    ++nonzero_words;
                    ++sample_nonzero;
                }
                const bool changed = previous_valid[tcs] &&
                    yudi_icc_tcs_cmd_equal(&previous[tcs], &current, slot) == 0;
                if ((sample == 0 && nonzero) || changed) {
                    if (changed) {
                        ++cmd_changes;
                        ++sample_cmd_changes;
                    }
                    IOLog("yudi-gpuclk: rsc28 cmd sample=%u tcs=%u slot=%u "
                          "msgid=%08x addr=%08x data=%08x status=%08x "
                          "enabled=%u changed=%u history_unknown=1\n",
                          sample, tcs, slot, current.cmd_msgid[slot],
                          current.cmd_addr[slot], current.cmd_data[slot],
                          current.cmd_status[slot],
                          (current.enabled >> slot) & 1u, changed);
                }
            }
            previous[tcs] = current;
            previous_valid[tcs] = 1;
        }
        IOLog("yudi-gpuclk: rsc28 sample=%u nonzero=%u cmd_changes=%u "
              "control_changes=%u read_failures=%u cumulative_read_failures=%u\n",
              sample, sample_nonzero, sample_cmd_changes, sample_control_changes,
              sample_read_failures, read_failures);
        if (sample + 1 < 12)
            IOSleep(100);
    }
    IOLog("yudi-gpuclk: rsc28 summary scan=done samples=12 tcs=3 "
          "nonzero_word_observations=%u cmd_changes=%u control_changes=%u "
          "read_failures=%u aggregate_from_history=0 echo_eligible=0 rpmh_writes=0 "
          "ownership=unknown generation=unknown\n",
          nonzero_words, cmd_changes, control_changes, read_failures);
    db_map.map->release();
    rsc_map.map->release();
    return (!db_rc && aux_ok_count == 10 && !read_failures)
        ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t runStage29FullIccEvidence()
{
    static const char *const kAuxNames[] = {
        "ACV", "CE0", "CN0", "CO0", "MC0", "MM0", "MM1",
        "QUP0", "QUP1", "QUP2", "SH0", "SH1", "SN0", "SN1",
        "SN2", "SN3", "SN4", "SN7"
    };
    Mapping db_map, rsc_map;
    if (!db_map.mapWindow(YUDI_ICC_CMD_DB_BASE, YUDI_ICC_CMD_DB_SIZE, true) ||
        !rsc_map.mapWindow(YUDI_ICC_APPS_RSC_BASE, YUDI_ICC_APPS_RSC_SIZE, true)) {
        IOLog("yudi-gpuclk: rsc29 map failed db=%d rsc=%d\n",
              db_map.map != nullptr, rsc_map.map != nullptr);
        if (db_map.map) db_map.map->release();
        if (rsc_map.map) rsc_map.map->release();
        return KERN_FAILURE;
    }

    YudiCmdDb db = {};
    const void *db_bytes = reinterpret_cast<const void *>(
        const_cast<uint32_t *>(db_map.words));
    const int db_rc = yudi_cmd_db_init(&db, db_bytes, YUDI_ICC_CMD_DB_SIZE);
    unsigned aux_ok_count = 0;
    for (unsigned i = 0; i < sizeof(kAuxNames) / sizeof(kAuxNames[0]); ++i) {
        YudiCmdDbEntry entry = {};
        YudiIccBcmAux aux = {};
        int lookup_rc = -1, decode_rc = -1;
        if (!db_rc) {
            lookup_rc = yudi_cmd_db_lookup(&db, kAuxNames[i], &entry);
            if (!lookup_rc)
                decode_rc = yudi_icc_bcm_aux_decode(entry.aux, entry.aux_bytes, &aux);
        }
        if (!decode_rc) ++aux_ok_count;
        IOLog("yudi-gpuclk: rsc29 aux[%u] %s db_rc=%d lookup_rc=%d "
              "decode_rc=%d slave=%u addr=%05x len=%u unit=%u width=%u "
              "vcd=%u reserved=%u raw=",
              i, kAuxNames[i], db_rc, lookup_rc, decode_rc,
              entry.slave, entry.address, entry.aux_bytes, aux.unit, aux.width,
              aux.vcd, aux.reserved);
        if (entry.aux && entry.aux_bytes == 8) {
            const uint8_t *a = entry.aux;
            IOLog("%02x%02x%02x%02x%02x%02x%02x%02x\n",
                  a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        } else {
            IOLog("unavailable\n");
        }
    }

    YudiMmio io = {};
    io.read = readMmio;
    io.udelay = delayMmio;
    io.ctx = &rsc_map;
    const uint32_t cells[10] = {2,3, 0,2, 1,2, 3,0, 4,1};
    const uint32_t hw_config = rsc_map.read(0x0c);
    YudiIccRscConfig cfg = {};
    const int cfg_rc = yudi_icc_rsc_config_parse(cells, 10, 2, hw_config, &cfg);
    IOLog("yudi-gpuclk: rsc29 config hw=%08x rc=%d max_tcs=%u ncpt=%u "
          "total=%u active=%u@%u sleep=%u@%u wake=%u@%u control=%u@%u "
          "fast=%u@%u; read-only no clear/trigger/write\n",
          hw_config, cfg_rc, cfg.max_tcs, cfg.ncpt, cfg.total_tcs,
          cfg.group[YUDI_ICC_TCS_ACTIVE].count,
          cfg.group[YUDI_ICC_TCS_ACTIVE].offset,
          cfg.group[YUDI_ICC_TCS_SLEEP].count,
          cfg.group[YUDI_ICC_TCS_SLEEP].offset,
          cfg.group[YUDI_ICC_TCS_WAKE].count,
          cfg.group[YUDI_ICC_TCS_WAKE].offset,
          cfg.group[YUDI_ICC_TCS_CONTROL].count,
          cfg.group[YUDI_ICC_TCS_CONTROL].offset,
          cfg.group[YUDI_ICC_TCS_FAST_PATH].count,
          cfg.group[YUDI_ICC_TCS_FAST_PATH].offset);

    unsigned read_failures = 0, records = 0;
    const uint32_t read_sequence = 1;
    const unsigned limit = cfg_rc ? 0 : cfg.total_tcs;
    for (unsigned tcs = 0; tcs < limit && tcs < 16; ++tcs) {
        YudiIccTcsSnapshot s = {};
        if (yudi_icc_read_tcs_snapshot_n(&io, tcs, &s)) {
            ++read_failures;
            continue;
        }
        uint32_t complete_mask = 0;
        for (unsigned slot = 0; slot < YUDI_ICC_MAX_CMDS; ++slot) {
            if ((s.cmd_status[slot] >> 16) & 1u)
                complete_mask |= 1u << slot;
            const bool nonzero = s.cmd_msgid[slot] || s.cmd_addr[slot] ||
                                 s.cmd_data[slot] || s.cmd_status[slot] ||
                                 (s.enabled & (1u << slot));
            if (!nonzero) continue;
            ++records;
            IOLog("yudi-gpuclk: rsc29 cmd seq=%u tcs=%u slot=%u msgid=%08x "
                  "addr=%08x data=%08x status=%08x enabled=%u\n",
                  read_sequence, tcs, slot, s.cmd_msgid[slot], s.cmd_addr[slot],
                  s.cmd_data[slot], s.cmd_status[slot], (s.enabled >> slot) & 1u);
        }
        YudiRscEvidence evidence = {};
        yudi_rsc_evidence_classify(s.control, s.status, s.enabled, s.wait_mask,
                                   complete_mask, read_sequence, &evidence);
        IOLog("yudi-gpuclk: rsc29 state seq=%u tcs=%u control=%08x status=%08x "
              "enabled=%08x wait=%08x irq=%08x complete_mask=%04x activity=%u "
              "completion=%u ownership=unknown freshness=read_snapshot_only\n",
              read_sequence, tcs, s.control, s.status, s.enabled, s.wait_mask,
              s.irq_status, complete_mask, evidence.activity, evidence.completion);
    }
    IOLog("yudi-gpuclk: rsc29 summary aux_ok=%u/18 db_rc=%d cfg_rc=%d "
          "tcs_limit=%u records=%u read_failures=%u ownership=unknown "
          "generation=unknown lock_unified=0 aggregate_from_history=0 "
          "client_requests=not_available_in_xnu_provider_model rpmh_writes=0\n",
          aux_ok_count, db_rc, cfg_rc, limit, records, read_failures);
    db_map.map->release();
    rsc_map.map->release();
    return (!db_rc && !cfg_rc && aux_ok_count == 18 && !read_failures)
        ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t runStage26RscHistoryAudit()
{
    Mapping rsc_map;
    if (!rsc_map.mapWindow(YUDI_ICC_APPS_RSC_BASE, YUDI_ICC_APPS_RSC_SIZE, true)) {
        IOLog("yudi-gpuclk: rsc26 map failed; no TCS reads\n");
        return KERN_FAILURE;
    }
    YudiMmio io = {};
    io.read = readMmio;
    io.udelay = delayMmio;
    io.ctx = &rsc_map;
    const uint32_t cells[10] = {2,3, 0,2, 1,2, 3,0, 4,1};
    const uint32_t hw_config = rsc_map.read(0x0c);
    YudiIccRscConfig cfg = {};
    int cfg_rc = yudi_icc_rsc_config_parse(cells, 10, 2, hw_config, &cfg);
    IOLog("yudi-gpuclk: rsc26 hw_config=%08x cfg_rc=%d max_tcs=%u ncpt=%u "
          "total=%u active=%u@%u sleep=%u@%u wake=%u@%u control=%u@%u "
          "fast=%u@%u; read-only full DRV2 history\n",
          hw_config, cfg_rc, cfg.max_tcs, cfg.ncpt, cfg.total_tcs,
          cfg.group[YUDI_ICC_TCS_ACTIVE].count,
          cfg.group[YUDI_ICC_TCS_ACTIVE].offset,
          cfg.group[YUDI_ICC_TCS_SLEEP].count,
          cfg.group[YUDI_ICC_TCS_SLEEP].offset,
          cfg.group[YUDI_ICC_TCS_WAKE].count,
          cfg.group[YUDI_ICC_TCS_WAKE].offset,
          cfg.group[YUDI_ICC_TCS_CONTROL].count,
          cfg.group[YUDI_ICC_TCS_CONTROL].offset,
          cfg.group[YUDI_ICC_TCS_FAST_PATH].count,
          cfg.group[YUDI_ICC_TCS_FAST_PATH].offset);

    unsigned records = 0, bcm_records = 0, failures = 0, tcs_read = 0;
    const unsigned limit = cfg_rc ? 0 : cfg.total_tcs;
    for (unsigned tcs = 0; tcs < limit && tcs < 16; ++tcs) {
        YudiIccTcsSnapshot s = {};
        int rc = yudi_icc_read_tcs_snapshot_n(&io, tcs, &s);
        if (rc) { ++failures; continue; }
        ++tcs_read;
        IOLog("yudi-gpuclk: rsc26 tcs%u control=%08x status=%08x "
              "enabled=%08x wait=%08x irq=%08x\n",
              tcs, s.control, s.status, s.enabled, s.wait_mask, s.irq_status);
        for (unsigned cmd = 0; cmd < YUDI_ICC_MAX_CMDS; ++cmd) {
            const uint32_t a = s.cmd_addr[cmd], d = s.cmd_data[cmd];
            const bool nonzero = s.cmd_msgid[cmd] || a || d ||
                                 s.cmd_status[cmd] || (s.enabled & (1u << cmd));
            if (!nonzero) continue;
            ++records;
            const bool bcm = ((a >> 16) & 0xf) == 5;
            if (bcm) ++bcm_records;
            IOLog("yudi-gpuclk: rsc26 cmd tcs=%u slot=%u msgid=%08x "
                  "addr=%08x data=%08x status=%08x enabled=%u bcm=%u "
                  "commit=%u valid=%u x=%u y=%u history_unknown=1\n",
                  tcs, cmd, s.cmd_msgid[cmd], a, d, s.cmd_status[cmd],
                  (s.enabled >> cmd) & 1u, bcm,
                  (d >> 30) & 1u, (d >> 29) & 1u,
                  (d >> 14) & 0x3fffu, d & 0x3fffu);
        }
    }
    IOLog("yudi-gpuclk: rsc26 summary scan=%s tcs_read=%u records=%u bcm=%u failures=%u "
          "aggregate_from_history=0 echo_eligible=0 rpmh_writes=0 "
          "lock_unified=0 cm3_release=0 hfi_init=0\n",
          cfg_rc ? "skipped" : (failures ? "partial" : "done"),
          tcs_read, records, bcm_records, failures);
    rsc_map.map->release();
    return (!cfg_rc && !failures) ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t runStage19SmmuAudit(YudiMmio *cc_io)
{
    int clock_rc = 0;
    Mapping smmu;
    YudiSmmuAuditIo io = {};
    YudiSmmuAudit audit;

    /* Same shared HLOS1 vote as stage2; on success the request is retained
     * because another consumer may own it. Failure blocks SMMU access. */
    clock_rc = yudi_gpu_smmu_hlos1_enable(cc_io);
    IOLog("yudi-gpuclk: smmu19 hlos1_rc=%d cbcr=%08x\n", clock_rc,
          cc_io->read(cc_io->ctx, YUDI_GPU_SMMU_HLOS1_CLK_OFFSET));
    if (clock_rc < 0) return KERN_FAILURE;
    if (!smmu.mapWindow(YUDI_SMMU_BASE, YUDI_SMMU_WINDOW_BYTES, true)) {
        IOLog("yudi-gpuclk: smmu19 map failed; no SMMU read\n");
        return KERN_FAILURE;
    }
    io.cookie = &smmu;
    io.read32 = readSmmuAudit;
    const int rc = yudi_smmu_audit_run(&io, YUDI_SMMU_WINDOW_BYTES, &audit);
    IOLog("yudi-gpuclk: smmu19 audit rc=%d phase=%u reads=%u\n", rc,
          audit.phase, audit.reads);
    if (rc == YUDI_SMMU_AUDIT_OK)
        logSmmu19(audit);
    else if (audit.geometry.id0)
        IOLog("yudi-gpuclk: smmu19 partial id0=%08x id1=%08x id2=%08x\n",
              audit.geometry.id0, audit.geometry.id1, audit.geometry.id2);
    smmu.map->release();
    return rc == YUDI_SMMU_AUDIT_OK ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t runStage18DryRun(void)
{
    static uint64_t tables[kDryRunTablePages * 512]
        __attribute__((aligned(4096)));
    static YudiGmuMemoryPlan plan;
    YudiGmuMemoryConfig config = {};
    config.backing_base = kDryRunBackingBase;
    config.backing_limit = kDryRunBackingLimit;
    config.table_physical = kDryRunTablePhysical;
    config.hfi_iova = 0x60100000u;
    config.log_iova = 0x60104000u;
    config.input_bits = 32;
    config.output_bits = 40;
    config.leaf_budget = 128;

    IOLog("yudi-gpuclk: dryrun18 begin offline; no MMIO, no SMMU activation, "
          "synthetic backing=%08x table=%llx\n",
          kDryRunBackingBase, (unsigned long long)kDryRunTablePhysical);
    IOLog("yudi-gpuclk: dryrun18 firmware=%llu bytes\n",
          (unsigned long long)native_adreno_firmware_image_size);
    const int rc = yudi_gmu_memory_plan(
        native_adreno_firmware_image,
        static_cast<size_t>(native_adreno_firmware_image_size), &config,
        tables, kDryRunTablePages, &plan);
    IOLog("yudi-gpuclk: dryrun18 plan rc=%d blocks=%u leaves=%u tables=%u "
          "root=%llx backing_end=%llx\n",
          rc, (unsigned)plan.block_count, (unsigned)plan.leaf_pages,
          (unsigned)plan.table_pages,
          (unsigned long long)plan.root_physical, plan.backing_end);
    for (unsigned i = 0; i < plan.block_count; ++i) {
        const YudiGmuMemoryBlock *block = &plan.blocks[i];
        IOLog("yudi-gpuclk: dryrun18 block[%u] iova=%08x bytes=%u "
              "mapped=%u phys=%llx region=%u persistent=%u\n",
              i, block->iova, block->bytes, block->mapped_bytes,
              (unsigned long long)block->physical, block->region,
              block->persistent);
    }
    IOLog("yudi-gpuclk: dryrun18 deferred sid=5 mask=400 bank/asid/id0-id2 "
          "read/attach; hfi=%08x log=%08x\n",
          config.hfi_iova, config.log_iova);
    return rc ? KERN_FAILURE : KERN_SUCCESS;
}
} // namespace

static void clockLogRegistry(void)
{
    YudiRscRegistrySnapshot r = {};
    if (yudi_rsc_runtime_registry_snapshot(&r) != 0) return;
    IOLog("yudi-gpuclk: rsc-registry kbd=%u/%u power=%u/%u clock=%u/%u "
          "unregistered=%u releases=%u retained=%u last_release=%u tcs=%u "
          "cleanup=%u rc=%d state=%u blocked=%u,%u,%u\n",
          r.writers[YUDI_RSC_WRITER_KEYBOARD - 1].registered,
          r.writers[YUDI_RSC_WRITER_KEYBOARD - 1].same_lock,
          r.writers[YUDI_RSC_WRITER_GPU_POWER - 1].registered,
          r.writers[YUDI_RSC_WRITER_GPU_POWER - 1].same_lock,
          r.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].registered,
          r.writers[YUDI_RSC_WRITER_GPU_CLOCK - 1].same_lock,
          r.unregistered_known_writers, r.release_count, r.retained_count,
          r.last_release_owner, r.last_release_tcs,
          r.last_release_cleanup_complete, r.last_release_rc, r.lease_state,
          r.tcs_blocked[0], r.tcs_blocked[1], r.tcs_blocked[2]);
}

static int runCommonCxVote(YudiMmio *rsc_io, unsigned *tcs)
{
    unsigned lock_arg = 0;
    const bool lock = PE_parse_boot_argn("yudi-rsc-lock", &lock_arg,
                                          sizeof(lock_arg)) && lock_arg;
    const YudiCxLeaseClient client = {
        YUDI_RSC_WRITER_GPU_CLOCK,
        {YUDI_RSC_WRITER_KEYBOARD, YUDI_RSC_WRITER_GPU_POWER}, 2,
        nullptr, nullptr, nullptr, nullptr,
    };
    int selected = 0, cleanup = 0;
    const int rc = yudi_cx_vote_with_lease(rsc_io, tcs, &client, lock,
                                           &selected, &cleanup);
    if (rc && lock)
        IOLog("yudi-gpuclk: CX vote/lease rc=%d selected=%u cleanup=%u\n",
              rc, selected, cleanup);
    if (lock) clockLogRegistry();
    return rc;
}

extern "C" kern_return_t yudi_gpuclk_probe(void)
{
    unsigned stage = 0, delay = 120;
    if (!PE_parse_boot_argn("yudi-gpuclk", &stage, sizeof(stage)) || !stage)
        return KERN_SUCCESS;
    const int stage_class = yudi_clock_stage_classify(stage);
    if ((stage > 30 && stage != 40) || stage == 27 || !stage) {
        IOLog("yudi-gpuclk: stage=%u unsupported; 1=GPUCC read, 2=AHB/SMMU gates, 3=GCC/GPLL0 read, 4=A1 transaction, 5=AHB trace, 6=CLK_DIS_WAIT=8 + AHB trace, 7=read-only GMU/GBIF access, 8=read-only GBIF time series, 9=read-only GPUCC/GCC route table, 10=GPUCC measurement v1, 11=measurement v2 (GCC debug CBCR/postdiv), 12=HUB RCG 150 MHz + AHB branch readback, 13=read-only hub BCR/CBCR/RCG audit, 14=stage12 sequence + failure-point hub audit, 15=branch write probe (freq_measure control, memnoc/ahb), 16=GMU/XO RCG rows + 0x911c access-width probe, 17=read-only GMU/HFI preflight, 18=offline memory/SMMU dry-run (no MMIO), 19=read-only GPU SMMU ownership audit, 20=real contiguous page allocation + declared table audit (no SMMU MMIO), 21=reviewed SID5 context+attach (one-shot, retained on failure; no CM3/HFI), 22=stage21 + prealloc/payload load and TCM readback (no prepare/CM3 release/HFI), 23=stage22 + HFI/log init and prepare register readback (CM3 stays reset; no HFI INIT), 24=read-only PDC/RSC/AO prerequisite audit (no firmware/SMMU/prepare/CM3/HFI/ICC/AOP), 25=read-only ICC command-db/topology/BCM/QoS/RSC audit (no RPMh/CX/CM3/HFI), 26=read-only full DRV2 TCS history/shared-voter audit (no RPMh writes/echo/CM3/HFI), 28=read-only missing BCM aux and ACTIVE TCS0-2 time series (no writes/echo), 29=read-only all18 apps BCM aux plus full configured DRV2 TCS snapshot (no writes/echo/owner claim), 30=sessionized read-only apps plus yudi-icc-display=1 optional display RSC sampling (no writes/echo/commit), 31=CM3/FW_INIT only, 32=HFI INIT plus matching ACK, 33+=EXEC/CP/ring/fence, 40=independent yudi-icc-census-v1 apps DRV2 read-only snapshot (no display/floor/write phases)\n", stage);
        return KERN_INVALID_ARGUMENT;
    }
    PE_parse_boot_argn("yudi-gpuclk-delay", &delay, sizeof(delay));
    if (stage == 30) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_30) return KERN_FAILURE;
        unsigned include_display = 0;
        PE_parse_boot_argn("yudi-icc-display", &include_display,
                            sizeof(include_display));
        if (include_display > 1)
            return KERN_INVALID_ARGUMENT;
        const int sample_rc = yudi_icc_sampling_run(include_display);
        return sample_rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
    }
    if (stage == 40) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_40) return KERN_FAILURE;
        const int census_rc = yudi_icc_census_run();
        return census_rc == 0 ? KERN_SUCCESS : KERN_FAILURE;
    }
    if (stage == 29)
        return runStage29FullIccEvidence();
    if (stage == 28) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_28) return KERN_FAILURE;
        return runStage28AuxAndTcsSeries();
    }
    if (stage == 26) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_26) return KERN_FAILURE;
        return runStage26RscHistoryAudit();
    }
    if (stage == 25) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_25) return KERN_FAILURE;
        return runStage25IccAudit();
    }
    if (stage == 18) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_18) return KERN_FAILURE;
        return runStage18DryRun();
    }
    if (stage == 20) {
        if (stage_class != YUDI_CLOCK_STAGE_EXIT_20) return KERN_FAILURE;
        return runStage20MemoryAudit();
    }
    IOLog("yudi-gpuclk: stage=%u delay=%us; CX power then %s\n",
          stage, delay,
          stage == 2 ? "AHB/SMMU gates" :
          (stage == 3 ? "GPUCC+GCC/GPLL0 read-only snapshot" :
           (stage == 4 ? "A1 missing GPLL0_DIV/AHB + GMU/HUB RCG, sampled and rolled back" :
            (stage == 5 ? "single AHB write and bounded read trace" :
             (stage == 6 ? "CLK_DIS_WAIT=8 before CX enable + AHB trace, restore after collapse" :
              (stage == 7 ? "non-AHB prerequisite screen + five read-only GMU/GBIF registers" :
               (stage == 8 ? "non-AHB prerequisite screen + read-only GBIF HALT/ACK time series" :
                (stage == 9 ? "non-AHB prerequisite screen + read-only 27-entry GPUCC/GCC route table" :
                 (stage == 10 ? "GPUCC measurement v1 arg (now runs v2 code)" :
                  (stage == 11 ? "GPUCC measurement v2 incl. GCC debug CBCR/postdiv, registers restored" :
                   (stage == 12 ? "HUB RCG 150 MHz row, ahb tap before/after, AHB bit0 readback, restored" :
                    (stage == 13 ? "read-only audit of hub BCR/CBCR/RCG, GDSCR and GPLL0 votes" :
                     (stage == 14 ? "stage12 HUB/AHB sequence plus the 28-entry audit at the refusal point" :
                      (stage == 15 ? "branch write probe: freq_measure control then memnoc/ahb bit0, restored" :
                      (stage == 16 ? "GMU/XO RCG rows then the 0x911c repeat/byte/halfword write probe, each step flushed, restored" :
                       (stage == 17 ? "read-only GMU/HFI preflight: GMU/GPU windows, 26-entry audit, local HFI table" :
                        (stage == 19 ? "read-only GPU SMMU ID/geometry/SMR/S2CR/CB ownership audit; zero SMMU writes" :
                         (stage == 21 ? "SID5 context+attach; ACTLR=32b; one-shot retention; no CM3/HFI" :
                          (stage == 22 ? "stage21 + firmware prealloc/payload load; CM3 stays reset; no HFI" :
                           (stage == 23 ? "stage22 + HFI/log init and prepare readback; CM3 reset; no HFI INIT" :
                            (stage == 24 ? "read-only PDC/RSC/AO audit; no firmware/SMMU/prepare/CM3/HFI" :
                "GPUCC read-only clocks"))))))))))))))))))))); IOSleep(delay * 1000);

    Mapping cc, rsc;
    if (!cc.mapWindow(kGpuCcBase, kGpuCcSize, false) ||
        !rsc.mapWindow(kRscBase, kRscSize, false)) {
        IOLog("yudi-gpuclk: map failed cc=%d rsc=%d\n", cc.words != nullptr, rsc.words != nullptr);
        if (cc.map) cc.map->release();
        if (rsc.map) rsc.map->release();
        return KERN_FAILURE;
    }
    YudiMmio cc_io = ops(&cc), rsc_io = ops(&rsc);
    unsigned tcs = 99;
    uint32_t original = 0;
    int gate_rc = 0, collapse_rc = 0, gcc_rc = 0, a1_rc = 0;
    YudiGpuA1Result a1 = {};
    YudiAhbTrace trace = {};
    YudiCxClkDisWait wait_state = {};
    int wait_rc = 0, wait_restore_rc = 0;
    int access_rc = 0;
    uint32_t access_missing = 0;
    bool smmu21_keep_cx = false;
    bool smmu22_keep_cx = false;
    bool prepare23_keep_cx = false;
    bool measure_keep_cx = false;
    bool hub_keep_cx = false;
    bool branch_keep_cx = false;
    bool rcg_keep_cx = false;
    bool variant_keep_cx = false;
    int ahb_state = 0, smmu_state = 0;
    bool ahb_changed = false, smmu_changed = false;
    int rc = runCommonCxVote(&rsc_io, &tcs);
    IOLog("yudi-gpuclk: CX vote rc=%d tcs=%u\n", rc, tcs);
    if (rc) goto out;

    if (stage == 6) {
        wait_rc = yudi_cx_gdsc_set_clk_dis_wait(&cc_io, 8, &wait_state);
        IOLog("yudi-gpuclk: wait set rc=%d original=%08x gdscr=%08x\n",
              wait_rc, wait_state.original, cc.read(YUDI_CX_GDSCR_OFFSET));
        if (wait_rc < 0) {
            rc = wait_rc;
            goto out;
        }
    }

    rc = yudi_cx_gdsc_enable(&cc_io, &original);
    IOLog("yudi-gpuclk: CX enable rc=%d gdscr=%08x hw_ctrl=%08x\n",
          rc, cc.read(YUDI_CX_GDSCR_OFFSET), cc.read(YUDI_CX_HW_CTRL_OFFSET));
    if (rc) goto out;

    for (const Register &r : kClocks)
        IOLog("yudi-gpuclk: cc+0x%04x %s=%08x\n", r.offset, r.name, cc.read(r.offset));

    if (stage == 2) {
        ahb_state = yudi_gpu_ahb_enable(&cc_io);
        ahb_changed = ahb_state > 0;
        IOLog("yudi-gpuclk: gate ahb enable rc=%d value=%08x\n",
              ahb_state, cc.read(YUDI_GPU_AHB_CLK_OFFSET));
        smmu_state = yudi_gpu_smmu_hlos1_enable(&cc_io);
        smmu_changed = smmu_state > 0;
        IOLog("yudi-gpuclk: gate smmu_hlos1 enable rc=%d value=%08x\n",
              smmu_state, cc.read(YUDI_GPU_SMMU_HLOS1_CLK_OFFSET));
        if (ahb_state < 0) gate_rc = ahb_state;
        if (!gate_rc && smmu_state < 0) gate_rc = smmu_state;

        /* Shared request bits have no global owner count. Once set by this
         * boot they are retained; stage2 must not clear a possible new
         * consumer's reference during this invocation. */
        if (ahb_changed)
            IOLog("yudi-gpuclk: gate ahb retained value=%08x\n",
                  cc.read(YUDI_GPU_AHB_CLK_OFFSET));
        if (smmu_changed)
            IOLog("yudi-gpuclk: gate smmu_hlos1 retained value=%08x\n",
                  cc.read(YUDI_GPU_SMMU_HLOS1_CLK_OFFSET));
    }

    if (stage == 3) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, true)) {
            gcc_rc = -1;
            IOLog("yudi-gpuclk: gcc map failed; no GCC access\n");
        } else {
            static const Register kGcc[] = {
                {"gpll0_mode", 0x0}, {"gpll0_opmode", 0x4},
                {"gpll0_l_val", 0x10},
                {"gpll0_alpha", 0x14}, {"gpll0_user_ctl", 0x18},
                {"gpll0_user_ctl_u", 0x1c}, {"gpll0_config_ctl", 0x20},
                {"gpll0_vote", 0x62018}, {"gpu_gpll0_branches", 0x62000},
                {"gpu_cfg_ahb", 0x81004}, {"ddrss_gpu_axi", 0x81154},
                {"gpu_memnoc_gfx", 0x81010}, {"gpu_snoc_dvm", 0x81018},
            };
            for (const Register &r : kGcc)
                IOLog("yudi-gpuclk: gcc+0x%05x %s=%08x\n",
                      r.offset, r.name, gcc.read(r.offset));
            gcc.map->release();
        }

        /* qcom,cape-gpucc LUCID_OLE register layout, read-only. The first
         * block also contains GPUCC PLL0 at 0x0; these offsets never alias
         * the separate GCC GPLL0 snapshot above. */
        static const Register kGpuPll[] = {
            {"pll_mode", 0x00}, {"pll_opmode", 0x04},
            {"pll_state", 0x08}, {"pll_status", 0x0c},
            {"pll_l_val", 0x10}, {"pll_alpha", 0x14},
            {"pll_user_ctl", 0x18}, {"pll_user_ctl_u", 0x1c},
            {"pll_config_ctl", 0x20}, {"pll_config_ctl_u", 0x24},
            {"pll_config_ctl_u1", 0x28}, {"pll_test_ctl", 0x2c},
            {"pll_test_ctl_u", 0x30}, {"pll_test_ctl_u1", 0x34},
            {"pll_test_ctl_u2", 0x38},
        };
        const uint32_t pll_bases[] = {0x0000u, 0x1000u};
        for (uint32_t base : pll_bases) {
            for (const Register &r : kGpuPll)
                IOLog("yudi-gpuclk: gpucc+0x%04x gpu_pll%u_%s=%08x\n",
                      base + r.offset, base ? 1u : 0u, r.name,
                      cc.read(base + r.offset));
        }
        IOLog("yudi-gpuclk: gpucc+0x9534 cape_probe_status=%08x\n",
              cc.read(0x9534));
        for (const Register &r : kHubAudit)
            IOLog("yudi-gpuclk: gpucc+0x%04x %s=%08x\n",
                  r.offset, r.name, cc.read(r.offset));
    }

    if (stage == 5) {
        int trace_rc = yudi_gpu_ahb_trace(&cc_io, &trace);
        IOLog("yudi-gpuclk: ahb trace rc=%d created=%u before=%08x write=%08x "
              "crc9120=%08x->%08x cx_apb912c=%08x->%08x\n",
              trace_rc, trace.write_count, trace.before, trace.write_value,
              trace.crc_before, trace.crc_after,
              trace.cx_apb_before, trace.cx_apb_after);
        for (unsigned i = 0; i < trace.sample_count; ++i)
            IOLog("yudi-gpuclk: ahb sample[%u] nominal_us=%u value=%08x\n",
                  i, trace.sample_us[i], trace.samples[i]);
        if (trace_rc < 0) gate_rc = trace_rc;
    }

    if (stage == 6) {
        unsigned wait_now = 0;
        wait_rc = yudi_cx_gdsc_clk_dis_wait(&cc_io, &wait_now);
        IOLog("yudi-gpuclk: wait before ahb rc=%d value=%u gdscr=%08x\n",
              wait_rc, wait_now, cc.read(YUDI_CX_GDSCR_OFFSET));
        if (wait_rc < 0 || wait_now != 8) {
            if (!wait_rc) wait_rc = -5;
            gate_rc = wait_rc;
            IOLog("yudi-gpuclk: ahb trace skipped; CLK_DIS_WAIT not readback=8\n");
        } else {
            int trace_rc = yudi_gpu_ahb_trace(&cc_io, &trace);
            IOLog("yudi-gpuclk: ahb trace rc=%d created=%u before=%08x write=%08x "
                  "crc9120=%08x->%08x cx_apb912c=%08x->%08x\n",
                  trace_rc, trace.write_count, trace.before, trace.write_value,
                  trace.crc_before, trace.crc_after,
                  trace.cx_apb_before, trace.cx_apb_after);
            for (unsigned i = 0; i < trace.sample_count; ++i)
                IOLog("yudi-gpuclk: ahb sample[%u] nominal_us=%u value=%08x\n",
                      i, trace.sample_us[i], trace.samples[i]);
            if (trace_rc < 0) gate_rc = trace_rc;
        }
    }

    if (stage == 7) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, true)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: access gcc map failed; no GPU/GMU mapping\n");
        } else {
            YudiMmio gcc_io = ops(&gcc);
            access_rc = yudi_gpu_access_prerequisites(&cc_io, &gcc_io,
                                                      &access_missing);
            IOLog("yudi-gpuclk: access prerequisites rc=%d missing=%08x "
                  "(AHB/RCG not required; ICC bandwidth not proven)\n",
                  access_rc, access_missing);
            gcc.map->release();
        }

        if (!access_rc && !access_missing) {
            constexpr uint64_t kGpuPageBase = 0x03d0f000;
            constexpr uint64_t kGmuPageBase = 0x03d7e000;
            Mapping gpu, gmu;
            if (!gpu.mapWindow(kGpuPageBase, 0x1000, true) ||
                !gmu.mapWindow(kGmuPageBase, 0x1000, true)) {
                access_rc = -1;
                IOLog("yudi-gpuclk: access map failed gpu=%d gmu=%d; no read\n",
                      gpu.words != nullptr, gmu.words != nullptr);
                if (gmu.map) gmu.map->release();
                if (gpu.map) gpu.map->release();
            } else {
                /* Helpers translate against the full stock windows; adapt
                 * those offsets to the two separately mapped 4KiB pages. */
                AccessPage gpu_page = {&gpu, 0xf000u};
                AccessPage gmu_page = {&gmu, 0x16000u};
                YudiMmio gpu_view = {};
                YudiMmio gmu_view = {};
                gpu_view.read = readAccessPage; gpu_view.ctx = &gpu_page;
                gmu_view.read = readAccessPage; gmu_view.ctx = &gmu_page;
                for (unsigned i = 0; i < YUDI_GPU_ACCESS_READ_COUNT; ++i) {
                    YudiGpuAccessRead access = {};
                    IOLog("yudi-gpuclk: access read begin[%u]\n", i);
                    int read_rc = yudi_gpu_access_read(i, &gpu_view, &gmu_view,
                                                       &access);
                    IOLog("yudi-gpuclk: access read rc=%d index=%u role=%u "
                          "word=%05x phys=%08llx off=%05x value=%08x\n",
                          read_rc, i, access.role, access.word,
                          (unsigned long long)access.physical,
                          access.offset, access.value);
                    if (read_rc) {
                        access_rc = read_rc;
                        break;
                    }
                    switch (i) {
                    case YUDI_GPU_ACCESS_CM3_SYSRESET:
                        IOLog("yudi-gpuclk: gmu cm3_sysreset=%08x\n", access.value);
                        break;
                    case YUDI_GPU_ACCESS_FW_INIT_RESULT:
                        IOLog("yudi-gpuclk: gmu fw_init_result=%08x\n", access.value);
                        break;
                    case YUDI_GPU_ACCESS_HFI_CTRL_STATUS:
                        IOLog("yudi-gpuclk: gmu hfi_ctrl_status=%08x\n", access.value);
                        break;
                    case YUDI_GPU_ACCESS_GBIF_HALT:
                        IOLog("yudi-gpuclk: gpu gbif_halt=%08x\n", access.value);
                        break;
                    case YUDI_GPU_ACCESS_GBIF_HALT_ACK:
                        IOLog("yudi-gpuclk: gpu gbif_halt_ack=%08x\n", access.value);
                        break;
                    }
                }
                gmu.map->release();
                gpu.map->release();
            }
        } else if (!access_rc) {
            IOLog("yudi-gpuclk: access prerequisites blocked; "
                  "GPU/GMU not mapped\n");
        }
    }

    if (stage == 8) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, true)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: gbif gcc map failed; no GPU mapping\n");
        } else {
            YudiMmio gcc_io = ops(&gcc);
            access_rc = yudi_gpu_access_prerequisites(&cc_io, &gcc_io,
                                                      &access_missing);
            IOLog("yudi-gpuclk: access prerequisites rc=%d missing=%08x "
                  "(AHB/RCG not required; ICC bandwidth not proven)\n",
                  access_rc, access_missing);
            gcc.map->release();
        }

        if (!access_rc && !access_missing) {
            constexpr uint64_t kGpuPageBase = 0x03d0f000;
            Mapping gpu;
            if (!gpu.mapWindow(kGpuPageBase, 0x1000, true)) {
                access_rc = -1;
                IOLog("yudi-gpuclk: gbif GPU page map failed; no read\n");
            } else {
                AccessPage gpu_page = {&gpu, 0xf000u};
                YudiMmio gpu_view = {};
                gpu_view.read = readAccessPage;
                gpu_view.udelay = delayMmio;
                gpu_view.ctx = &gpu_page;
                YudiGbifTrace gbif = {};
                access_rc = yudi_gpu_gbif_trace(&gpu_view, &gbif);
                IOLog("yudi-gpuclk: gbif trace rc=%d samples=%u\n",
                      access_rc, gbif.sample_count);
                for (unsigned i = 0; i < gbif.sample_count; ++i)
                    IOLog("yudi-gpuclk: gbif sample[%u] nominal_us=%u halt=%08x ack=%08x\n",
                          i, gbif.sample_us[i], gbif.samples[i].halt,
                          gbif.samples[i].ack);
                gpu.map->release();
            }
        } else if (!access_rc) {
            IOLog("yudi-gpuclk: gbif prerequisites blocked; GPU not mapped\n");
        }
    }

    if (stage == 4) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, false)) {
            a1_rc = -1;
            IOLog("yudi-gpuclk: a1 gcc map failed; no GCC write\n");
        } else {
            YudiMmio gcc_io = ops(&gcc);
            A1ObserverContext observer = {&cc, &gcc};
            IOLog("yudi-gpuclk: a1 pre gcc62000=%08x vote62018=%08x "
                  "gmu=%08x/%08x hub=%08x/%08x ahb911c=%08x div942c=%08x "
                  "div9430=%08x\n",
                  gcc.read(0x62000), gcc.read(0x62018),
                  cc.read(0x9318), cc.read(0x931c),
                  cc.read(0x93ec), cc.read(0x93f0), cc.read(0x911c),
                  cc.read(0x942c), cc.read(0x9430));
            a1_rc = yudi_gpu_a1_run(&cc_io, &gcc_io, observeA1, &observer, &a1);
            IOLog("yudi-gpuclk: a1 rc=%d phase=%d error=%d rollback=%d "
                  "created_gcc=%u created_ahb=%u attempted=%u/%u "
                  "cfg_written=%u/%u ahb_read=%08x held=%u retained=%u "
                  "fatal=%u keep_cx=%u\n",
                  a1_rc, a1.phase, a1.error_phase, a1.rollback_rc,
                  a1.gcc_created, a1.ahb_created,
                  a1.gmu_attempted, a1.hub_attempted,
                  a1.gmu_cfg_written, a1.hub_cfg_written,
                  a1.ahb_readback, a1.ahb_held, a1.retained,
                  a1.fatal, a1.keep_cx);
            IOLog("yudi-gpuclk: a1 post gcc62000=%08x gmu=%08x/%08x "
                  "hub=%08x/%08x ahb911c=%08x\n",
                  gcc.read(0x62000), cc.read(0x9318), cc.read(0x931c),
                  cc.read(0x93ec), cc.read(0x93f0), cc.read(0x911c));
            gcc.map->release();
        }
    }

    if (stage == 9) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, true)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: route gcc map failed; no reads\n");
        } else {
            YudiMmio gcc_io = {};
            gcc_io.read = readMmio;
            gcc_io.ctx = &gcc;
            access_rc = yudi_gpu_access_prerequisites(&cc_io, &gcc_io,
                                                      &access_missing);
            IOLog("yudi-gpuclk: route prerequisites rc=%d missing=%08x "
                  "(AHB/RCG not required)\n", access_rc, access_missing);
            if (!access_rc && !access_missing) {
                for (unsigned i = 0; i < yudi_gpu_route_read_count(); ++i) {
                    YudiGpuRouteRead route = {};
                    int read_rc = yudi_gpu_route_read(i, &cc_io, &gcc_io,
                                                      &route);
                    IOLog("yudi-gpuclk: route[%u] %s window=%u offset=%05x "
                          "rc=%d value=%08x\n",
                          i, yudi_gpu_route_name(i), route.window,
                          route.offset, read_rc, route.value);
                    if (read_rc) {
                        access_rc = read_rc;
                        break;
                    }
                }
            } else if (!access_rc) {
                IOLog("yudi-gpuclk: route prerequisites blocked; no reads\n");
            }
            gcc.map->release();
        }
    }

    if (stage == 10 || stage == 11) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, false)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: measure gcc map failed; no measurement\n");
        } else {
            YudiMmio gcc_io = ops(&gcc);
            /* Positive control first: cxo must report its nominal rate on real
             * hardware; the remaining entries are sampled as they are. */
            static const unsigned kMeasureSources[] = {
                7u,  /* cxo */
                0u,  /* ahb */
                2u,  /* cx_apb */
                4u,  /* cx_gmu */
                14u, /* hub_aon */
                16u, /* memnoc_gfx */
                12u, /* gx_gmu */
                22u  /* measure_only_gx_gfx3d */
            };
            for (unsigned i = 0;
                 i < sizeof(kMeasureSources) / sizeof(kMeasureSources[0]); ++i) {
                unsigned source = kMeasureSources[i];
                YudiGpuMeasureResult measure = {};
                int measure_rc = yudi_gpu_measure_run(&cc_io, &gcc_io, source,
                                                      &measure);
                IOLog("yudi-gpuclk: measure[%u] %s sel=%02x rc=%d short=%u "
                      "full=%u rate_hz=%llu clock_off=%d no_edges=%d "
                      "polls=%u/%u restored=%d\n",
                      i, yudi_gpu_measure_source_name(source), measure.source_sel,
                      measure_rc, measure.raw_short, measure.raw_full,
                      (unsigned long long)measure.rate_hz, measure.clock_off,
                      measure.no_edges, measure.polls_short, measure.polls_full,
                      measure.restored);
                if (measure_rc) {
                    if (measure_rc == YUDI_GPU_MEASURE_RESTORE)
                        measure_keep_cx = true;
                    access_rc = measure_rc;
                    break;
                }
                if (i == 0) {
                    bool control = measure.rate_hz >= 18000000ull &&
                                   measure.rate_hz <= 20000000ull;
                    IOLog("yudi-gpuclk: measure control cxo=%s rate_hz=%llu\n",
                          control ? "ok" : "failed",
                          (unsigned long long)measure.rate_hz);
                }
            }
            IOLog("yudi-gpuclk: measure done rc=%d mux=%08x postdiv=%08x "
                  "cbcr=%08x gcc_mux=%08x gcc_postdiv=%08x gcc_cbcr=%08x "
                  "ctl=%08x status=%08x xo4=%08x\n",
                  access_rc, cc.read(YUDI_GPU_MEASURE_GPUCC_DEBUG_MUX),
                  cc.read(YUDI_GPU_MEASURE_GPUCC_POSTDIV),
                  cc.read(YUDI_GPU_MEASURE_GPUCC_CBCR),
                  gcc.read(YUDI_GPU_MEASURE_GCC_DEBUG_MUX),
                  gcc.read(YUDI_GPU_MEASURE_GCC_POSTDIV),
                  gcc.read(YUDI_GPU_MEASURE_GCC_DEBUG_CBCR),
                  gcc.read(YUDI_GPU_MEASURE_GCC_MEASURE_CTL),
                  gcc.read(YUDI_GPU_MEASURE_GCC_MEASURE_STATUS),
                  gcc.read(YUDI_GPU_MEASURE_GCC_XO_DIV4_CBCR));
            gcc.map->release();
        }
    }

    if (stage == 12) {
        Mapping gcc;
        if (!gcc.mapWindow(kGccBase, kGccSize, false)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: hubahb gcc map failed; no measurement\n");
        } else {
            YudiMmio gcc_io = ops(&gcc);
            HubAhbMeasureContext measure_ctx = {&cc_io, &gcc_io};
            YudiHubAhbResult hub = {};
            int hub_rc = yudi_gpu_hub_ahb_run(
                &cc_io, measureAhbTap, &measure_ctx, &hub);
            IOLog("yudi-gpuclk: hubahb rc=%d before cfg=%08x%08x div=%08x "
                  "ahb=%08x rate=%llu\n",
                  hub_rc, hub.cmd_before, hub.cfg_before, hub.div_before,
                  hub.branch_before, (unsigned long long)hub.rate_before_hz);
            IOLog("yudi-gpuclk: hubahb rcg root_rc=%d cfg_rc=%d programmed=%08x "
                  "cmd=%08x div=%08x rate_after_rcg=%llu div_nonzero=%d\n",
                  hub.root_rc, hub.configure_rc, hub.cfg_programmed,
                  hub.cmd_after_cfg, hub.div_after_rcg,
                  (unsigned long long)hub.rate_after_rcg_hz,
                  hub.div_nonzero_observed);
            IOLog("yudi-gpuclk: hubahb ahb ours=%d writes=%u write=%08x "
                  "held=%d samples=%u rate_after_ahb=%llu\n",
                  hub.ahb_ours, hub.ahb_write_count, hub.branch_write_value,
                  hub.ahb_held, hub.sample_count,
                  (unsigned long long)hub.rate_after_ahb_hz);
            for (unsigned i = 0; i < hub.sample_count; ++i)
                IOLog("yudi-gpuclk: hubahb sample[%u] nominal_us=%u value=%08x\n",
                      i, hub.sample_us[i], hub.samples[i]);
            IOLog("yudi-gpuclk: hubahb restore cmd=%08x cfg=%08x div=%08x "
                  "ahb=%08x restored=%d\n",
                  hub.cmd_after, hub.cfg_after, hub.div_after,
                  hub.branch_after, hub.restored);
            if (hub_rc) {
                if (hub_rc == YUDI_HUB_AHB_RESTORE)
                    hub_keep_cx = true;
                access_rc = hub_rc;
            }
            gcc.map->release();
        }
    }

    if (stage == 13) {
        Mapping cc_ro, gcc_ro;
        if (!cc_ro.mapWindow(kGpuCcBase, kGpuCcSize, true) ||
            !gcc_ro.mapWindow(kGccBase, kGccSize, true)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: hubaudit map failed cc=%d gcc=%d; no reads\n",
                  cc_ro.words != nullptr, gcc_ro.words != nullptr);
            if (gcc_ro.map) gcc_ro.map->release();
            if (cc_ro.map) cc_ro.map->release();
        } else {
            YudiMmio cc_ro_io = ops(&cc_ro);
            YudiMmio gcc_ro_io = ops(&gcc_ro);
            for (unsigned i = 0; i < yudi_gpu_hub_audit_count(); ++i) {
                uint32_t value = 0;
                int read_rc = yudi_gpu_hub_audit_read(i, &cc_ro_io, &gcc_ro_io,
                                                      &value);
                IOLog("yudi-gpuclk: hubaudit[%u] %s window=%u offset=%05x "
                      "rc=%d value=%08x\n",
                      i, yudi_gpu_hub_audit_name(i),
                      (unsigned)yudi_gpu_hub_audit_window(i),
                      yudi_gpu_hub_audit_offset(i), read_rc, value);
                if (read_rc) {
                    access_rc = read_rc;
                    break;
                }
            }
            gcc_ro.map->release();
            cc_ro.map->release();
        }
    }

    if (stage == 14) {
        Mapping gcc, cc_ro, gcc_ro;
        if (!gcc.mapWindow(kGccBase, kGccSize, false) ||
            !cc_ro.mapWindow(kGpuCcBase, kGpuCcSize, true) ||
            !gcc_ro.mapWindow(kGccBase, kGccSize, true)) {
            access_rc = -1;
            IOLog("yudi-gpuclk: hubahb14 map failed gcc=%d cc_ro=%d gcc_ro=%d\n",
                  gcc.words != nullptr, cc_ro.words != nullptr,
                  gcc_ro.words != nullptr);
            if (gcc_ro.map) gcc_ro.map->release();
            if (cc_ro.map) cc_ro.map->release();
            if (gcc.map) gcc.map->release();
        } else {
            YudiMmio gcc_io = ops(&gcc);
            YudiMmio cc_ro_io = ops(&cc_ro);
            YudiMmio gcc_ro_io = ops(&gcc_ro);
            HubAhbMeasureContext measure_ctx = {&cc_io, &gcc_io};
            HubAuditContext audit_ctx = {&cc_ro_io, &gcc_ro_io};
            YudiHubAhbResult hub = {};
            int hub_rc = yudi_gpu_hub_ahb_run_observed(
                &cc_io, measureAhbTap, &measure_ctx, observeHubAudit,
                &audit_ctx, &hub);
            IOLog("yudi-gpuclk: hubahb14 rc=%d before=%08x/%08x div=%08x "
                  "ahb=%08x rate=%llu rcg=%08x root_rc=%d cfg_rc=%d\n",
                  hub_rc, hub.cmd_before, hub.cfg_before, hub.div_before,
                  hub.branch_before, (unsigned long long)hub.rate_before_hz,
                  hub.cfg_programmed, hub.root_rc, hub.configure_rc);
            IOLog("yudi-gpuclk: hubahb14 rate_after_rcg=%llu ours=%d held=%d "
                  "write=%08x samples=%u rate_after_ahb=%llu\n",
                  (unsigned long long)hub.rate_after_rcg_hz, hub.ahb_ours,
                  hub.ahb_held, hub.branch_write_value, hub.sample_count,
                  (unsigned long long)hub.rate_after_ahb_hz);
            for (unsigned i = 0; i < hub.sample_count; ++i)
                IOLog("yudi-gpuclk: hubahb14 sample[%u] nominal_us=%u value=%08x\n",
                      i, hub.sample_us[i], hub.samples[i]);
            IOLog("yudi-gpuclk: hubahb14 restore cmd=%08x cfg=%08x div=%08x "
                  "ahb=%08x restored=%d\n",
                  hub.cmd_after, hub.cfg_after, hub.div_after,
                  hub.branch_after, hub.restored);
            if (hub_rc) {
                if (hub_rc == YUDI_HUB_AHB_RESTORE)
                    hub_keep_cx = true;
                access_rc = hub_rc;
            }
            gcc_ro.map->release();
            cc_ro.map->release();
            gcc.map->release();
        }
    }

    if (stage == 15) {
        YudiBranchProbeResult probe = {};
        int probe_rc = yudi_gpu_branch_probe_run(&cc_io, &probe);
        IOLog("yudi-gpuclk: branchprobe15 rc=%d gx_gmu=%08x control=%d "
              "aborted=%d\n",
              probe_rc, probe.gx_gmu_raw, probe.control_ok, probe.aborted);
        const struct {
            const char *name;
            const YudiBranchProbeChannel *ch;
        } channels[] = {
            {"freq_measure", &probe.freq},
            {"memnoc_gfx", &probe.memnoc},
            {"ahb", &probe.ahb},
        };
        for (const auto &entry : channels) {
            const YudiBranchProbeChannel *ch = entry.ch;
            IOLog("yudi-gpuclk: branchprobe15 %s raw=%08x write=%08x "
                  "already=%d force_off=%d writes=%u samples=%u stuck=%d "
                  "clk_off=%d/%d after=%08x clk_off_restored=%d restored=%d\n",
                  entry.name, ch->raw, ch->write_value, ch->already_set,
                  ch->force_off, ch->write_count, ch->sample_count, ch->stuck,
                  ch->clk_off_before, ch->clk_off_held, ch->after_restore,
                  ch->clk_off_restored, ch->restored);
            for (unsigned i = 0; i < ch->sample_count; ++i)
                IOLog("yudi-gpuclk: branchprobe15 %s sample[%u] nominal_us=%u "
                      "value=%08x\n",
                      entry.name, i, ch->sample_us[i], ch->samples[i]);
        }
        if (probe_rc) {
            if (probe_rc == YUDI_BRANCH_PROBE_RESTORE)
                branch_keep_cx = true;
            access_rc = probe_rc;
        }
    }

    if (stage == 16) {
        {
            Mapping gcc;
            if (!gcc.mapWindow(kGccBase, kGccSize, false)) {
                access_rc = -1;
                IOLog("yudi-gpuclk: rcgprobe16c gcc map failed; no measurement\n");
            } else {
                YudiMmio gcc_io = ops(&gcc);
                HubAhbMeasureContext measure_ctx = {&cc_io, &gcc_io};
                YudiRcgProbeResult rcg = {};
                int rcg_rc = yudi_gpu_rcg_probe_run_observed(
                    &cc_io, measureAhbTap, &measure_ctx, observeRcgStep,
                    nullptr, &rcg);
                IOLog("yudi-gpuclk: rcgprobe16c rc=%d gmu root/cfg=%d/%d "
                      "xo root/cfg=%d/%d taps_rc=%d/%d/%d\n",
                      rcg_rc, rcg.gmu.root_rc, rcg.gmu.cfg_rc,
                      rcg.xo.root_rc, rcg.xo.cfg_rc, rcg.rate_before_rc,
                      rcg.rate_gmu_rc, rcg.rate_xo_rc);
                IOLog("yudi-gpuclk: rcgprobe16c taps cxo=%llu cx_gmu=%llu "
                      "gx_gmu=%llu cx_gmu_after=%llu cxo_after=%llu\n",
                      (unsigned long long)rcg.cxo_before_hz,
                      (unsigned long long)rcg.cx_gmu_before_hz,
                      (unsigned long long)rcg.gx_gmu_before_hz,
                      (unsigned long long)rcg.cx_gmu_after_hz,
                      (unsigned long long)rcg.cxo_after_hz);
                IOLog("yudi-gpuclk: rcgprobe16c gmu prog=%08x after=%08x/%08x "
                      "xo prog=%08x after=%08x/%08x\n",
                      rcg.gmu.cfg_programmed, rcg.gmu.cmd_after_program,
                      rcg.gmu.cfg_after_program, rcg.xo.cfg_programmed,
                      rcg.xo.cmd_after_program, rcg.xo.cfg_after_program);
                IOLog("yudi-gpuclk: rcgprobe16c restore gmu=%08x/%08x "
                      "xo=%08x/%08x restored=%d\n",
                      rcg.gmu_cmd_restored, rcg.gmu_cfg_restored,
                      rcg.xo_cmd_restored, rcg.xo_cfg_restored, rcg.restored);
                if (rcg_rc) {
                    if (rcg_rc == YUDI_RCG_PROBE_RESTORE)
                        rcg_keep_cx = true;
                    access_rc = rcg_rc;
                }
                gcc.map->release();
            }
        }
        {
            YudiAhbVariantResult variant = {};
            int variant_rc = yudi_gpu_ahb_variant_run_observed(
                &cc_io, observeAhbStep, nullptr, &variant);
            IOLog("yudi-gpuclk: ahbvariant16c rc=%d raw=%08x already=%d "
                  "force_off=%d write=%08x writes=%u\n",
                  variant_rc, variant.raw, variant.already_set,
                  variant.force_off, variant.write_value,
                  variant.write_count);
            IOLog("yudi-gpuclk: ahbvariant16c repeat first=%08x stuck=%d "
                  "samples=%u\n",
                  variant.first_after_write, variant.repeat_stuck,
                  variant.sample_count);
            for (unsigned i = 0; i < variant.sample_count; ++i)
                IOLog("yudi-gpuclk: ahbvariant16c sample[%u] nominal_us=%u "
                      "value=%08x\n",
                      i, variant.sample_us[i], variant.samples[i]);
            IOLog("yudi-gpuclk: ahbvariant16c context changed=%u "
                  "after_restore=%08x restored=%d\n",
                  variant.context_changed, variant.after_restore,
                  variant.restored);
            if (variant_rc) {
                if (variant_rc == YUDI_AHB_VARIANT_RESTORE)
                    variant_keep_cx = true;
                access_rc = variant_rc;
            }
        }
    }

    if (stage == 19) {
        const int smmu_rc = runStage19SmmuAudit(&cc_io);
        IOLog("yudi-gpuclk: smmu19 stage rc=%d\n", smmu_rc);
        if (smmu_rc != KERN_SUCCESS) access_rc = -1;
    }

    if (stage == 21) {
        const int smmu_rc = runStage21Context(&cc_io, &smmu21_keep_cx);
        IOLog("yudi-gpuclk: smmu21 stage rc=%d keep_cx=%d\n", smmu_rc,
              smmu21_keep_cx);
        if (smmu_rc != KERN_SUCCESS) access_rc = -1;
    }

    if (stage == 22) {
        const int load_rc = runStage22FirmwareLoad(&cc_io, &smmu22_keep_cx);
        IOLog("yudi-gpuclk: load22 stage rc=%d keep_cx=%d\n", load_rc,
              smmu22_keep_cx);
        if (load_rc != KERN_SUCCESS) access_rc = -1;
    }

    if (stage == 23) {
        const int prepare_rc = runStage23Prepare(&cc_io, &prepare23_keep_cx);
        smmu22_keep_cx = smmu22_keep_cx || prepare23_keep_cx;
        IOLog("yudi-gpuclk: prepare23 stage rc=%d keep_cx=%d\n",
              prepare_rc, prepare23_keep_cx);
        if (prepare_rc != KERN_SUCCESS) access_rc = -1;
    }

    if (stage == 24) {
        const int prereq_rc = runStage24PrereqAudit(&cc_io);
        IOLog("yudi-gpuclk: prereq24 stage rc=%d; CX follows common restore\n",
              prereq_rc);
        if (prereq_rc != KERN_SUCCESS) access_rc = -1;
    }

    if (stage == 17) {
        Mapping gmu, gpu;
        const bool gmu_ok = gmu.mapWindow(kGmuWindowBase, kGmuWindowSize, true);
        const bool gpu_ok = gpu.mapWindow(kGpuWindowBase, kGpuWindowSize, true);
        if (!gmu_ok || !gpu_ok) {
            access_rc = -1;
            IOLog("yudi-gpuclk: gmu17 map failed gmu=%d gpu=%d\n",
                  gmu_ok, gpu_ok);
        } else {
            YudiMmio gmu_io = ops(&gmu);
            YudiMmio gpu_io = ops(&gpu);
            IOLog("yudi-gpuclk: gmu17 audit=%u (read-only)\n",
                  yudi_gmu_audit_count());
            for (unsigned i = 0; i < yudi_gmu_audit_count(); ++i) {
                uint32_t value = 0;
                const int read_rc = yudi_gmu_audit_read(
                    i, &cc_io, &gmu_io, &gpu_io, &value);
                IOLog("yudi-gpuclk: gmu17[%u] %s window=%u offset=%05x "
                      "rc=%d value=%08x\n",
                      i, yudi_gmu_audit_name(i),
                      yudi_gmu_audit_window(i), yudi_gmu_audit_offset(i),
                      read_rc, value);
            }
            const uint64_t hfi_iova = 0x60100000ull;
            YudiHfiTable table = {};
            const int init_rc =
                yudi_hfi_table_init(&table, static_cast<uint32_t>(hfi_iova));
            const int validate_rc = yudi_hfi_table_validate(
                &table, static_cast<uint32_t>(hfi_iova));
            const int iova_rc = yudi_gmu_platform_hfi_iova(hfi_iova);
            IOLog("yudi-gpuclk: gmu17 hfi init=%d validate=%d iova=%d "
                  "version=%u size=%u num_q=%u active=%u\n",
                  init_rc, validate_rc, iova_rc, table.version, table.size,
                  table.num_q, table.num_active_q);
            for (unsigned i = 0; i < YUDI_HFI_QUEUE_COUNT; ++i)
                IOLog("yudi-gpuclk: gmu17 queue[%u] start=%08x\n", i,
                      yudi_hfi_queue_start(static_cast<uint32_t>(hfi_iova),
                                           i));
            for (unsigned i = 0; i < yudi_gmu_platform_route_count(); ++i) {
                const YudiGmuSmmuRoute *route = yudi_gmu_platform_route(i);
                IOLog("yudi-gpuclk: gmu17 route[%u] %s sid=%u mask=%03x "
                      "valid=%d\n",
                      i, route->client, route->sid, route->mask,
                      yudi_gmu_platform_route_valid(route->sid, route->mask));
            }
            if (init_rc || validate_rc || iova_rc)
                access_rc = -1;
            gmu.map->release();
            gpu.map->release();
        }
    }

    if (smmu22_keep_cx) {
        IOLog("yudi-gpuclk: load22 firmware/context/resources retained; "
              "keeping CX uncollapsed; CM3 remains in reset\n");
    } else if (smmu21_keep_cx) {
        IOLog("yudi-gpuclk: smmu21 context/resources retained; keeping CX "
              "uncollapsed and shared requests set for postmortem\n");
    } else if (stage == 4 && a1.keep_cx) {
        IOLog("yudi-gpuclk: a1 restoration failed; keeping CX uncollapsed "
              "and shared requests set for postmortem\n");
    } else if (hub_keep_cx) {
        IOLog("yudi-gpuclk: hub/ahb restoration failed; keeping CX "
              "uncollapsed and shared requests set for postmortem\n");
    } else if (branch_keep_cx) {
        IOLog("yudi-gpuclk: branch probe restore failed; keeping CX "
              "uncollapsed and shared requests set for postmortem\n");
    } else if (rcg_keep_cx) {
        IOLog("yudi-gpuclk: rcg probe restore failed; keeping CX "
              "uncollapsed and shared requests set for postmortem\n");
    } else if (variant_keep_cx) {
        IOLog("yudi-gpuclk: ahb variant restore failed; keeping CX "
              "uncollapsed and shared requests set for postmortem\n");
    } else if (measure_keep_cx) {
        IOLog("yudi-gpuclk: measurement restore failed; keeping CX "
              "uncollapsed and shared requests set for postmortem\n");
    } else {
        collapse_rc = yudi_cx_gdsc_collapse(&cc_io, original);
        IOLog("yudi-gpuclk: collapse-write rc=%d gdscr=%08x hw_ctrl=%08x (off not polled)\n",
              collapse_rc, cc.read(YUDI_CX_GDSCR_OFFSET), cc.read(YUDI_CX_HW_CTRL_OFFSET));
    }
    if (!rc) rc = gate_rc ? gate_rc : (gcc_rc ? gcc_rc :
                  (a1_rc ? a1_rc : (access_rc ? access_rc : collapse_rc)));
out:
    if (wait_state.armed) {
        wait_restore_rc = yudi_cx_gdsc_restore_clk_dis_wait(&cc_io, &wait_state);
        IOLog("yudi-gpuclk: wait restore rc=%d original_wait=%u gdscr=%08x\n",
              wait_restore_rc,
              (wait_state.original & YUDI_CX_CLK_DIS_WAIT_MASK) >>
              YUDI_CX_CLK_DIS_WAIT_SHIFT,
              cc.read(YUDI_CX_GDSCR_OFFSET));
        if (!rc && wait_restore_rc < 0) rc = wait_restore_rc;
    }
    IOLog("yudi-gpuclk: end rc=%d gate=%d gcc=%d a1=%d access=%d collapse=%d wait_restore=%d; "
          "no GPUCC PLL/BCR/GX writes; stage7/8 GPU/GMU-window, stage9 GCC/GPUCC access and stage13/14 hub audit are read-only; stage10/11/12/14 write only debug mux/postdiv/CBCR/measure-ctl and the HUB RCG 0x93ec/0x93f0 plus AHB bit0; stage15 writes only bit0 of 0x9008/0x9150/0x911c and restores each baseline; stage16 writes only the GMU/XO RCG rows and bit0 of 0x911c with 32-bit accesses, all restored; the 8/16-bit variants were removed after they reset the SoC; stage16c force-flushes after every probe step; stage17 reads only GMU/GPU windows and builds the HFI table locally, no GPU writes\n",
          rc, gate_rc, gcc_rc, a1_rc, access_rc, collapse_rc, wait_restore_rc);
    rsc.map->release(); cc.map->release();
    return rc ? KERN_FAILURE : KERN_SUCCESS;
}

/* Opt-in stage31 SMMU / GMU-prepare / HFI handshake (yudi-gmu31-smmu=1..9).
 *   value 1: stage21 bank2/ASID5/SID5 context setup -> smmu-ready.
 *   value 2: stage23 prepare (CM3 held in reset) -> smmu-ready + prepare-ready.
 *   value 3: stage6b CM3 release + HFI_CTRL_INIT -> prepare-ready (6/6).
 *   value 4: stage6b + first live HFI v2 CMD/ACK round-trip (FEATURE_CTRL).
 *   value 5: stage6b + HFI boot sequence from live cmd-db (5/5 ACKs).
 *   value 6: stage6b + HFI boot sequence + OOB_GPU (SET bit30, ACK bit31)
 *            + HFI_MSG_START (id=10) + GX GDSCR (0x905c) before/after readback.
 *   value 7: value 6 + read-only RBBM/CP status/config snapshot once GX PWR_ON
 *            (bit31) is live, plus linked a730_sqe.fw header/size check.
 *   value 8: value 6 + isolated GPU SMMU cb[0]/ASID1/SID0 context +
 *            a730_sqe.fw upload + CP_THREAD_CONTROL + CP_ME_INIT +
 *            EVENT_WRITE fence smoke test.
 *   value 9: value 6 + load & authenticate a730_zap.{mdt,b01} via Qualcomm
 *            TZ SCM PAS_ID=13 (INIT_IMAGE -> MEM_SETUP -> AUTH_AND_RESET) +
 *            RBBM_SECVID_TRUST_CNTL (0xf400) before/after (no CP_SQE_CNTL).
 * One-shot; never runs on a default boot. */
static void hfi_cache_civac(void *addr, size_t bytes)
{
    uint64_t ctr = 0;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    const size_t line = 4u << ((ctr >> 16) & 15u);
    const uintptr_t begin = reinterpret_cast<uintptr_t>(addr);
    const uintptr_t end = begin + bytes;
    for (uintptr_t at = begin & ~(line - 1u); at < end; at += line)
        __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static void run_qcom_scm_call4(uint64_t fn, uint64_t arginfo,
                               uint64_t a0, uint64_t a1, uint64_t a2,
                               uint64_t a3, uint64_t *r0, uint64_t *r1,
                               uint64_t *r2, uint64_t *r3)
{
    uint64_t cmd = fn;
    uint64_t session = 0ULL;
    uint64_t out0 = 0ULL, out1 = 0ULL, out2 = 0ULL, out3 = 0ULL;
    for (unsigned retry = 0u; retry < 64u; ++retry) {
        register uint64_t x0 __asm__("x0") = cmd;
        register uint64_t x1 __asm__("x1") = arginfo;
        register uint64_t x2 __asm__("x2") = a0;
        register uint64_t x3 __asm__("x3") = a1;
        register uint64_t x4 __asm__("x4") = a2;
        register uint64_t x5 __asm__("x5") = a3;
        register uint64_t x6 __asm__("x6") = session;
        register uint64_t x7 __asm__("x7") = 0ULL;
        __asm__ volatile("smc #0"
                         : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3),
                           "+r"(x4), "+r"(x5), "+r"(x6), "+r"(x7)
                         :
                         : "memory");
        out0 = x0;
        out1 = x1;
        out2 = x2;
        out3 = x3;
        session = x6;
        if (retry < 4u || (x0 != 1ULL && (int64_t)x0 != -55) || retry == 63u) {
            IOLog("yudi-gmu31: scm fn=%08llx r=%u x0=%016llx x1=%016llx "
                  "x6=%016llx\n",
                  (unsigned long long)fn, retry, (unsigned long long)x0,
                  (unsigned long long)x1, (unsigned long long)x6);
            flushStep("zap9-scm-retry");
        }
        /* Upstream qcom_scm-smc.c: on QCOM_SCM_INTERRUPTED (1), set a0=1
         * (NOT fn) and carry x6 session id on the next smc #0. */
        if (x0 == 1ULL) {
            cmd = 1ULL;
            continue;
        }
        /* QCOM_SCM_V2_EBUSY == -55 */
        if ((int64_t)x0 == -55) {
            cmd = fn;
            IODelay(1000);
            continue;
        }
        break;
    }
    *r0 = out0;
    *r1 = out1;
    *r2 = out2;
    *r3 = out3;
}

static void run_qcom_scm_call(uint64_t fn, uint64_t arginfo,
                              uint64_t a0, uint64_t a1, uint64_t a2,
                              uint64_t *r0, uint64_t *r1,
                              uint64_t *r2, uint64_t *r3)
{
    run_qcom_scm_call4(fn, arginfo, a0, a1, a2, 0ULL, r0, r1, r2, r3);
}

static void run_gpu_cp_smoke_test(void);

static void run_gpu_zap_pas13(void)
{
    const uint64_t mdt_sz = native_adreno_zap_mdt_image_size;
    const uint64_t b01_sz = native_adreno_zap_b01_image_size;
    if (mdt_sz == 0u || mdt_sz > 0x1000u || b01_sz == 0u || b01_sz > 0x1000u) {
        IOLog("yudi-gmu31: zap9 bad fw sizes mdt=%llu b01=%llu\n",
              (unsigned long long)mdt_sz, (unsigned long long)b01_sz);
        return;
    }

    uint32_t secvid_pre = 0xdeadbeefu;
    Mapping gpu_ro;
    if (gpu_ro.mapWindow(kGpuWindowBase, kGpuWindowSize, true)) {
        secvid_pre = gpu_ro.read(0xf400u * 4u);
        gpu_ro.map->release();
    }

    /* Allocate 2 MiB contiguous so we can pick a 1 MiB-aligned PA region for
     * a730_zap (ph[1].align=0x100000, vaddr=paddr=0x1000, filesz=0x8bc) plus
     * a separate page for the MDT metadata header. */
    const IOOptionBits options =
        static_cast<IOOptionBits>(kIODirectionInOut) |
        static_cast<IOOptionBits>(kIOMemoryMapperNone) |
        kIOMemoryPhysicallyContiguous;
    IOBufferMemoryDescriptor *buf =
        IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
            kernel_task, options, 0x200000u,
            static_cast<IOPhysicalAddress>(0xFFFFFFFFF000ULL));
    if (!buf) {
        IOLog("yudi-gmu31: zap9 alloc 2MiB failed\n");
        return;
    }
    if (buf->prepare() != kIOReturnSuccess) {
        IOLog("yudi-gmu31: zap9 prepare 2MiB failed\n");
        buf->release();
        return;
    }
    const uint64_t raw_pa = buf->getPhysicalAddress();
    uint8_t *raw_cpu = static_cast<uint8_t *>(buf->getBytesNoCopy());
    if (!raw_pa || !raw_cpu) {
        IOLog("yudi-gmu31: zap9 map 2MiB failed\n");
        buf->release();
        return;
    }
    const uint64_t zap_pa = (raw_pa + 0xFFFFFULL) & ~0xFFFFFULL;
    const size_t zap_off = (size_t)(zap_pa - raw_pa);
    if (zap_off + 0x3000u > 0x200000u) {
        IOLog("yudi-gmu31: zap9 alignment overflow\n");
        buf->release();
        return;
    }
    uint8_t *zap_cpu = raw_cpu + zap_off;
    uint8_t *meta_cpu = zap_cpu + 0x2000u;
    const uint64_t meta_pa = zap_pa + 0x2000u;

    memset(zap_cpu, 0, 0x3000u);
    /* Linux mdt_loader.c: offset = phdr->p_paddr - min_paddr.
     * a730_zap.mdt has a single PT_LOAD at paddr=0x1000, so min_paddr=0x1000
     * and b01 MUST be placed at zap_pa + 0x0000 (span ALIGN(0x8bc, 4K)=0x1000). */
    memcpy(zap_cpu, native_adreno_zap_b01_image, (size_t)b01_sz);
    memcpy(meta_cpu, native_adreno_zap_mdt_image, (size_t)mdt_sz);
    hfi_cache_civac(zap_cpu, 0x3000u);

    IOLog("yudi-gmu31: zap9 pre secvid=%08x zap_pa=%llx meta_pa=%llx "
          "mdt=%llu b01=%llu\n",
          secvid_pre, (unsigned long long)zap_pa,
          (unsigned long long)meta_pa, (unsigned long long)mdt_sz,
          (unsigned long long)b01_sz);
    flushStep("zap9-pre-init");

    uint64_t r0 = 0, r1 = 0, r2 = 0, r3 = 0;
    /* QCOM_SCM_PIL_PAS_INIT_IMAGE: fn=0x42000201,
     * arginfo=QCOM_SCM_ARGS(2, VAL=0, RW=2) = 0x82 */
    run_qcom_scm_call(0x42000201ULL, 0x82ULL, 13ULL, meta_pa, 0ULL,
                      &r0, &r1, &r2, &r3);
    IOLog("yudi-gmu31: zap9 init x0=%016llx x1=%016llx x2=%016llx\n",
          (unsigned long long)r0, (unsigned long long)r1,
          (unsigned long long)r2);
    flushStep("zap9-after-init");
    if (r0 != 0ULL) return;

    /* QCOM_SCM_PIL_PAS_MEM_SETUP: fn=0x42000202,
     * arginfo=QCOM_SCM_ARGS(3, VAL, VAL, VAL) = 0x03 */
    run_qcom_scm_call(0x42000202ULL, 0x03ULL, 13ULL, zap_pa, 0x1000ULL,
                      &r0, &r1, &r2, &r3);
    IOLog("yudi-gmu31: zap9 mem x0=%016llx x1=%016llx x2=%016llx\n",
          (unsigned long long)r0, (unsigned long long)r1,
          (unsigned long long)r2);
    flushStep("zap9-after-mem");
    if (r0 != 0ULL) return;

    /* QCOM_SCM_PIL_PAS_AUTH_AND_RESET: fn=0x42000205,
     * arginfo=QCOM_SCM_ARGS(1, VAL) = 0x01 */
    run_qcom_scm_call(0x42000205ULL, 0x01ULL, 13ULL, 0ULL, 0ULL,
                      &r0, &r1, &r2, &r3);
    IOLog("yudi-gmu31: zap9 auth x0=%016llx x1=%016llx x2=%016llx\n",
          (unsigned long long)r0, (unsigned long long)r1,
          (unsigned long long)r2);
    flushStep("zap9-after-auth");

    uint32_t secvid_post = 0xdeadbeefu;
    Mapping gpu_ro2;
    if (gpu_ro2.mapWindow(kGpuWindowBase, kGpuWindowSize, true)) {
        /* Never write RBBM_SECVID_TRUST_CNTL (0xf400) from HLOS on fused
         * SM8475: F964C0E0 proved it faults/stalls the calling thread. */
        secvid_post = gpu_ro2.read(0xf400u * 4u);
        gpu_ro2.map->release();
    }
    IOLog("yudi-gmu31: zap9 done secvid_before=%08x secvid_after=%08x\n",
          secvid_pre, secvid_post);
    flushStep("zap9-done");
    if (r0 == 0ULL) {
        run_gpu_cp_smoke_test();
    }
}

static uint32_t cp_odd_bit(uint32_t v)
{
    unsigned ones = 0u;
    while (v) {
        ones ^= (v & 1u);
        v >>= 1;
    }
    return ones ^ 1u;
}

static uint32_t cp_pm4_type7(uint32_t opcode, uint32_t count)
{
    return 0x70000000u | (count & 0x3fffu) | (cp_odd_bit(count) << 15) |
           ((opcode & 0x7fu) << 16) | (cp_odd_bit(opcode) << 23);
}

static void run_gpu_cp_smoke_test(void)
{
    static YudiSmmuMemoryIo gpu_mem;
    static ArmSmmu4KRange ranges[4];
    const uint64_t sqe_sz = native_adreno_sqe_firmware_image_size;
    if (sqe_sz <= 4u || sqe_sz - 4u > 19u * 4096u) {
        IOLog("yudi-gmu31: cp8 bad sqe_sz=%llu\n", (unsigned long long)sqe_sz);
        return;
    }
    const size_t sqe_payload_len = (size_t)(sqe_sz - 4u);

    int arc = yudi_smmu_memory_io_allocate(&gpu_mem, 36u);
    if (arc != 0 || !gpu_mem.mapping) {
        IOLog("yudi-gmu31: cp8 alloc failed rc=%d\n", arc);
        return;
    }

    uint8_t *base_cpu = static_cast<uint8_t *>(gpu_mem.mapping);
    const uint64_t backing_pa =
        gpu_mem.physical + (uint64_t)YUDI_SMMU_TABLE_PAGES * 4096u;
    uint8_t *backing_cpu = base_cpu + (size_t)YUDI_SMMU_TABLE_PAGES * 4096u;

    /* Layout inside 64 backing pages:
     *   [0..18]  19 pages: a730_sqe.fw payload (RX)   @ IOVA 0x00100000
     *   [19..26]  8 pages: ringbuffer 32 KiB (RW)     @ IOVA 0x00200000
     *   [27]      1 page : shadow/fence/scratch (RW)  @ IOVA 0x00210000
     *   [28]      1 page : pwrup_reglist (RO, zeros)  @ IOVA 0x00220000 */
    const uint64_t sqe_iova = 0x00100000u;
    const uint64_t rb_iova = 0x00200000u;
    const uint64_t fence_iova = 0x00210000u;
    const uint64_t pwrup_iova = 0x00220000u;

    const uint64_t sqe_pa = backing_pa;
    const uint64_t rb_pa = backing_pa + 19u * 4096u;
    const uint64_t fence_pa = backing_pa + 27u * 4096u;
    const uint64_t pwrup_pa = backing_pa + 28u * 4096u;

    uint8_t *sqe_cpu = backing_cpu;
    uint32_t *rb_cpu = reinterpret_cast<uint32_t *>(backing_cpu + 19u * 4096u);
    uint32_t *fence_cpu =
        reinterpret_cast<uint32_t *>(backing_cpu + 27u * 4096u);

    memcpy(sqe_cpu, native_adreno_sqe_firmware_image + 4, sqe_payload_len);
    fence_cpu[0] = 0u;           /* RPTR shadow @ 0x00210000 */
    fence_cpu[4] = 0xdead0001u;  /* EVENT_WRITE fence @ 0x00210010 */

    ranges[0].iova = sqe_iova;
    ranges[0].physical = sqe_pa;
    ranges[0].bytes = 19u * 4096u;
    ranges[0].permissions =
        ArmSmmu4KRead | ArmSmmu4KExecute | ArmSmmu4KPrivileged;
    ranges[0].writeback = 0;
    ranges[0].shareability = 2;

    ranges[1].iova = rb_iova;
    ranges[1].physical = rb_pa;
    ranges[1].bytes = 8u * 4096u;
    ranges[1].permissions =
        ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged;
    ranges[1].writeback = 0;
    ranges[1].shareability = 2;

    ranges[2].iova = fence_iova;
    ranges[2].physical = fence_pa;
    ranges[2].bytes = 4096u;
    ranges[2].permissions = ArmSmmu4KRead | ArmSmmu4KWrite;
    ranges[2].writeback = 0;
    ranges[2].shareability = 2;

    ranges[3].iova = pwrup_iova;
    ranges[3].physical = pwrup_pa;
    ranges[3].bytes = 4096u;
    ranges[3].permissions = ArmSmmu4KRead | ArmSmmu4KPrivileged;
    ranges[3].writeback = 0;
    ranges[3].shareability = 2;

    ArmSmmu4KConfig tcfg = {};
    tcfg.input_bits = 32;
    tcfg.output_bits = 36;
    tcfg.table_physical = gpu_mem.physical;
    tcfg.leaf_budget = 64;
    ArmSmmu4KResult tres = {};
    ArmSmmu4KStatus bs = ArmSmmu4KBuild(
        &tcfg, ranges, 4u, reinterpret_cast<uint64_t *>(gpu_mem.mapping),
        YUDI_SMMU_TABLE_PAGES, &tres);
    if (bs != ArmSmmu4KSuccess) {
        IOLog("yudi-gmu31: cp8 smmu table build failed st=%d\n", (int)bs);
        yudi_smmu_memory_io_release(&gpu_mem);
        return;
    }

    int pt = yudi_smmu_memory_publish_tables(&gpu_mem, tres.table_pages);
    int pb = yudi_smmu_memory_publish_backing(&gpu_mem);
    IOLog("yudi-gmu31: cp8 alloc pa=%llx tables=%zu pt=%d pb=%d\n",
          (unsigned long long)gpu_mem.physical, tres.table_pages, pt, pb);
    if (pt != 0 || pb != 0) {
        yudi_smmu_memory_io_release(&gpu_mem);
        return;
    }

    Mapping smmu;
    if (!smmu.mapWindow(YUDI_SMMU_BASE, YUDI_SMMU_WINDOW_BYTES, false)) {
        IOLog("yudi-gmu31: cp8 smmu map failed\n");
        yudi_smmu_memory_io_release(&gpu_mem);
        return;
    }

    const uint32_t id0 = smmu.read(0x20u);
    const uint32_t id2 = smmu.read(0x28u);
    ArmSmmu4KContextConfig ccfg = {};
    ccfg.id0 = id0;
    ccfg.id2 = id2;
    ccfg.lower = &tcfg;
    ccfg.lower_tables = &tres;
    ccfg.asid = 1u;
    ccfg.coherent_walk = 1;
    ccfg.stall_on_fault = 0;
    ccfg.continue_after_fault = 1;
    ArmSmmu4KContextImage cimg = {};
    ArmSmmu4KStatus es = ArmSmmu4KEncodeContext(&ccfg, &cimg);
    if (es != ArmSmmu4KSuccess) {
        IOLog("yudi-gmu31: cp8 encode cb0 failed st=%d\n", (int)es);
        smmu.map->release();
        yudi_smmu_memory_io_release(&gpu_mem);
        return;
    }

    /* Program isolated cb[0] (bank=0, ASID=1) and SMR[1]/S2CR[1] (SID=0,
     * mask=0). Never touches GMU's cb[2] or SMR[0]. */
    const uint32_t gr1 = 0x1000u;
    const uint32_t cb0 = 0x20000u;
    if (smmu.read(cb0 + 0x0u) & 1u) {
        IOLog("yudi-gmu31: cp8 cb0 busy sctlr=%08x\n", smmu.read(cb0 + 0x0u));
        smmu.map->release();
        yudi_smmu_memory_io_release(&gpu_mem);
        return;
    }
    smmu.write(cb0 + 0x00u, 0u);
    __sync_synchronize();
    smmu.write(gr1 + 0x800u, cimg.cba2r);
    smmu.write(gr1 + 0x000u, cimg.cbar);
    smmu.write(cb0 + 0x10u, cimg.tcr2);
    smmu.write(cb0 + 0x30u, cimg.tcr);
    smmu.write(cb0 + 0x20u, (uint32_t)cimg.ttbr0);
    smmu.write(cb0 + 0x24u, (uint32_t)(cimg.ttbr0 >> 32));
    smmu.write(cb0 + 0x28u, (uint32_t)cimg.ttbr1);
    smmu.write(cb0 + 0x2cu, (uint32_t)(cimg.ttbr1 >> 32));
    smmu.write(cb0 + 0x38u, cimg.mair0);
    smmu.write(cb0 + 0x3cu, cimg.mair1);
    smmu.write(cb0 + 0x58u, 0xffffffffu);
    smmu.write(cb0 + 0x04u, 0x32bu);
    __sync_synchronize();
    smmu.write(cb0 + 0x7f0u, 1u);
    smmu.write(cb0 + 0x7f8u, 0u);
    for (unsigned p = 0; p < 1000u; ++p) {
        if ((smmu.read(cb0 + 0x7fcu) & 1u) == 0u) break;
        IODelay(1);
    }
    smmu.write(cb0 + 0x00u, cimg.sctlr);
    __sync_synchronize();
    /* Attach user SID=0, mask=0x400 (SMR[1]) and LPAC SID=1, mask=0x400
     * (SMR[2]) -> bank 0 (covers {0,1,0x400,0x401}, leaves secure SID2 alone). */
    smmu.write(0x804u, 0x84000000u);
    smmu.write(0xc04u, 0x00000000u);
    smmu.write(0x808u, 0x84000001u);
    smmu.write(0xc08u, 0x00000000u);
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 cb0 attached sctlr=%08x fsr=%08x smr1=%08x "
          "s2cr1=%08x\n",
          smmu.read(cb0 + 0x00u), smmu.read(cb0 + 0x58u),
          smmu.read(0x804u), smmu.read(0xc04u));
    flushStep("cp8-cb0-attached");

    /* From here gpu_mem is intentionally retained for the boot. */
    gpu_mem.descriptor = nullptr;

    Mapping gpu;
    if (!gpu.mapWindow(kGpuWindowBase, kGpuWindowSize, false)) {
        IOLog("yudi-gmu31: cp8 gpu map failed\n");
        smmu.map->release();
        return;
    }
    IOLog("yudi-gmu31: cp8 gpu mapped ok\n");
    flushStep("cp8-gpu-mapped");

    /* Release both GBIF_HALT (0x3c45) and RBBM_GBIF_HALT (0x0016). */
    gpu.write(0x3c45u * 4u, 0u);
    gpu.write(0x0016u * 4u, 0u);
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 gbif released halt=%08x rbbm_halt=%08x\n",
          gpu.read(0x3c45u * 4u), gpu.read(0x0016u * 4u));
    flushStep("cp8-gbif-released");

    /* Minimal gen7_start pre-SQE hw_init from yudi stock msm_kgsl.ko:
     * UCHE/CP/RBBM/APRIV/TSB setup required before CP_SQE_CNTL = 1. */
    gpu.write(0x0e3au * 4u, 0x010240e0u); /* UCHE_GBIF_GX_CONFIG */
    gpu.write(0x050bu * 4u, 0xffffffffu); /* RBBM_PERFCTR_GPU_BUSY_MASKED */
    gpu.write(0x0e09u * 4u, 0xfffff000u); /* UCHE_TRAP_BASE_LO */
    gpu.write(0x0e0au * 4u, 0x0001ffffu); /* UCHE_TRAP_BASE_HI */
    gpu.write(0x0e07u * 4u, 0xfffff000u); /* UCHE_WRITE_THRU_BASE_LO */
    gpu.write(0x0e08u * 4u, 0x0001ffffu); /* UCHE_WRITE_THRU_BASE_HI */
    gpu.write(0x0e17u * 4u, 0x00800000u); /* UCHE_CACHE_WAYS */
    gpu.write(0x0e3cu * 4u, 0x0006690eu); /* UCHE_CMDQ_CONFIG */
    gpu.write(0x098du * 4u, 0x00000001u); /* CP_AHB_CNTL */
    gpu.write(0x0500u * 4u, 0x00000001u); /* RBBM_PERFCTR_CNTL */
    gpu.write(0x001fu * 4u, 0x40000000u); /* RBBM_INTERFACE_HANG_INT_CNTL */
    gpu.write(0x0e19u * 4u, 0x00000080u); /* UCHE_CLIENT_PF */
    gpu.write(0x084fu * 4u, 0x0000000bu); /* CP_PROTECT_CNTL */
    gpu.write(0x0844u * 4u, 0x0000006fu); /* CP_APRIV_CNTL */
    gpu.write(0x0ad0u * 4u, 0x0000000fu); /* CP_BV_APRIV_CNTL */
    gpu.write(0x0b31u * 4u, 0x0000000fu); /* CP_LPAC_APRIV_CNTL */
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 hwinit uche/cp done apriv=%08x prot=%08x ahb=%08x\n",
          gpu.read(0x0844u * 4u), gpu.read(0x084fu * 4u),
          gpu.read(0x098du * 4u));
    flushStep("cp8-hwinit-core");

    gpu.write(0xf803u * 4u, 0x00000000u); /* RBBM_SECVID_TSB_CNTL */
    gpu.write(0xf800u * 4u, 0xf0000000u); /* RBBM_SECVID_TSB_TRUSTED_BASE_LO */
    gpu.write(0xf801u * 4u, 0x00000000u); /* RBBM_SECVID_TSB_TRUSTED_BASE_HI */
    gpu.write(0xf802u * 4u, 0x10000000u); /* RBBM_SECVID_TSB_TRUSTED_SIZE */
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 tsb cntl=%08x base=%08x:%08x size=%08x\n",
          gpu.read(0xf803u * 4u), gpu.read(0xf801u * 4u),
          gpu.read(0xf800u * 4u), gpu.read(0xf802u * 4u));
    flushStep("cp8-hwinit-tsb");

    /* Program ringbuffer + SQE instruction base and clear SQE_HALT. */
    gpu.write(0x800u * 4u, (uint32_t)rb_iova);
    gpu.write(0x801u * 4u, (uint32_t)(rb_iova >> 32));
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 rb_base=%08x:%08x\n", gpu.read(0x801u * 4u),
          gpu.read(0x800u * 4u));
    flushStep("cp8-rb-base");

    gpu.write(0x802u * 4u, (2u << 8) | 12u); /* 8192 dw, 32 B block */
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 rb_cntl=%08x\n", gpu.read(0x802u * 4u));
    flushStep("cp8-rb-cntl");

    gpu.write(0x804u * 4u, (uint32_t)fence_iova);
    gpu.write(0x805u * 4u, (uint32_t)(fence_iova >> 32));
    gpu.write(0xa98u * 4u, (uint32_t)(fence_iova + 4u)); /* CP_BV_RB_RPTR_ADDR */
    gpu.write(0xa99u * 4u, (uint32_t)((fence_iova + 4u) >> 32));
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 rptr_addr=%08x:%08x bv_rptr=%08x:%08x\n",
          gpu.read(0x805u * 4u), gpu.read(0x804u * 4u),
          gpu.read(0xa99u * 4u), gpu.read(0xa98u * 4u));
    flushStep("cp8-rb-rptr-addr");

    gpu.write(0x807u * 4u, 0u);
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 wptr0=%08x\n", gpu.read(0x807u * 4u));
    flushStep("cp8-rb-wptr-zero");

    gpu.write(0x830u * 4u, (uint32_t)sqe_iova);
    gpu.write(0x831u * 4u, (uint32_t)(sqe_iova >> 32));
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 sqe_base=%08x:%08x\n", gpu.read(0x831u * 4u),
          gpu.read(0x830u * 4u));
    IOLog("yudi-gmu31: cp8 pre-sqe secvid=%08x int0_mask=%08x gbif_halt=%08x "
          "rbbm_st=%08x rbbm_st3=%08x\n",
          gpu.read(0xf400u * 4u), gpu.read(0x202u * 4u),
          gpu.read(0x3c45u * 4u), gpu.read(0x210u * 4u),
          gpu.read(0x213u * 4u));
    IOLog("yudi-gmu31: cp8 pre-sqe smmu scr0=%08x gfsr=%08x synr0=%08x "
          "synr1=%08x cb0_cbar=%08x cb0_cba2r=%08x cb0_fsr=%08x\n",
          smmu.read(0x00u), smmu.read(0x48u), smmu.read(0x50u),
          smmu.read(0x54u), smmu.read(gr1 + 0x000u), smmu.read(gr1 + 0x800u),
          smmu.read(cb0 + 0x58u));
    flushStep("cp8-sqe-base");

    /* Register CB0 GPU SMMU aperture and remote state with TZ (imported by
     * yudi stock msm_kgsl.ko: qcom_scm_kgsl_set_smmu_aperture /
     * qcom_scm_set_remote_state). */
    {
        uint64_t sr0 = 0, sr1 = 0, sr2 = 0, sr3 = 0;
        run_qcom_scm_call4(0x42000c1bULL, 0x04ULL, 0xffff0000ULL,
                           0xffffffffULL, 0xffffffffULL, 0xffffffffULL,
                           &sr0, &sr1, &sr2, &sr3);
        IOLog("yudi-gmu31: cp8 scm aperture x0=%016llx x1=%016llx x2=%016llx\n",
              (unsigned long long)sr0, (unsigned long long)sr1,
              (unsigned long long)sr2);
        flushStep("cp8-scm-aperture");
        sr0 = sr1 = sr2 = sr3 = 0;
        run_qcom_scm_call(0x4200010aULL, 0x02ULL, 0ULL, 13ULL, 0ULL,
                          &sr0, &sr1, &sr2, &sr3);
        IOLog("yudi-gmu31: cp8 scm rstate x0=%016llx x1=%016llx x2=%016llx\n",
              (unsigned long long)sr0, (unsigned long long)sr1,
              (unsigned long long)sr2);
        flushStep("cp8-scm-rstate");
    }

    {
        const uint32_t *sqe_w = reinterpret_cast<const uint32_t *>(sqe_cpu);
        IOLog("yudi-gmu31: cp8 cb0regs ttbr0=%08x:%08x tcr=%08x tcr2=%08x "
              "mair0=%08x actlr=%08x sctlr=%08x\n",
              smmu.read(cb0 + 0x24u), smmu.read(cb0 + 0x20u),
              smmu.read(cb0 + 0x30u), smmu.read(cb0 + 0x10u),
              smmu.read(cb0 + 0x38u), smmu.read(cb0 + 0x04u),
              smmu.read(cb0 + 0x00u));
        IOLog("yudi-gmu31: cp8 pre-halt sqe_cntl=%08x int0_st=%08x cp_fault=%08x "
              "sqe_w=%08x,%08x\n",
              gpu.read(0x808u * 4u), gpu.read(0x201u * 4u),
              gpu.read(0x821u * 4u), sqe_w[0], sqe_w[1]);
        flushStep("cp8-pre-halt");
        gpu.write(0x808u * 4u, 0u); /* CP_SQE_CNTL = 0 (halt/disable) */
        __sync_synchronize();
        IOLog("yudi-gmu31: cp8 sqe_zero=%08x int0_st=%08x cp_fault=%08x "
              "gfsr=%08x cb0_fsr=%08x\n",
              gpu.read(0x808u * 4u), gpu.read(0x201u * 4u),
              gpu.read(0x821u * 4u), smmu.read(0x48u), smmu.read(cb0 + 0x58u));
        flushStep("cp8-sqe-zero");
        gpu.write(0x808u * 4u, 2u); /* CP_SQE_CNTL = 2 (bit1 only) */
        __sync_synchronize();
        IOLog("yudi-gmu31: cp8 sqe_two=%08x int0_st=%08x cp_fault=%08x "
              "gfsr=%08x cb0_fsr=%08x\n",
              gpu.read(0x808u * 4u), gpu.read(0x201u * 4u),
              gpu.read(0x821u * 4u), smmu.read(0x48u), smmu.read(cb0 + 0x58u));
        flushStep("cp8-sqe-two");
    }

    gpu.write(0x808u * 4u, 1u); /* CP_SQE_CNTL = 1 */
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 sqe_cntl=%08x\n", gpu.read(0x808u * 4u));
    flushStep("cp8-sqe-cntl");

    /* Build 16-dword CP init + EVENT_WRITE fence packet. */
    const uint64_t ts_iova = fence_iova + 0x10u;
    const uint32_t sentinel = 0x12345678u;
    rb_cpu[0] = cp_pm4_type7(0x17u, 1u); /* CP_THREAD_CONTROL */
    rb_cpu[1] = 1u << 27;                /* CONCURRENT_BIN_DISABLE */
    rb_cpu[2] = cp_pm4_type7(0x48u, 7u); /* CP_ME_INIT */
    rb_cpu[3] = 0x0000094bu | (1u << 11);
    rb_cpu[4] = 3u;
    rb_cpu[5] = 0x20000000u;
    rb_cpu[6] = 2u;
    rb_cpu[7] = (uint32_t)pwrup_iova;
    rb_cpu[8] = (uint32_t)(pwrup_iova >> 32);
    rb_cpu[9] = 1u << 31;
    rb_cpu[10] = cp_pm4_type7(0x46u, 4u); /* CP_EVENT_WRITE */
    rb_cpu[11] = 0x31u | (1u << 27);      /* CACHE_CLEAN | enable TS */
    rb_cpu[12] = (uint32_t)ts_iova;
    rb_cpu[13] = (uint32_t)(ts_iova >> 32);
    rb_cpu[14] = sentinel;
    rb_cpu[15] = cp_pm4_type7(0x10u, 0u); /* CP_NOP pad to 16 dw */

    hfi_cache_civac(rb_cpu, 64u);
    hfi_cache_civac(fence_cpu, 64u);
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 before wptr=16\n");
    flushStep("cp8-before-wptr-16");
    gpu.write(0x807u * 4u, 16u); /* CP_RB_WPTR = 16 */
    __sync_synchronize();
    IOLog("yudi-gmu31: cp8 after wptr=16\n");
    flushStep("cp8-after-wptr-16");

    bool fence_ok = false;
    unsigned polls = 0u;
    uint32_t fsr = 0u, cp_fault = 0u, fval = 0u, srptr = 0u, rptr = 0u;
    for (unsigned p = 0u; p < 5000u; ++p) {
        polls = p + 1u;
        hfi_cache_civac(fence_cpu, 64u);
        fval = fence_cpu[4];
        srptr = fence_cpu[0];
        rptr = gpu.read(0x806u * 4u);
        fsr = smmu.read(cb0 + 0x58u);
        cp_fault = gpu.read(0x821u * 4u);
        if (fval == sentinel) {
            fence_ok = true;
            break;
        }
        if ((fsr & 0x80000000u) != 0u || cp_fault != 0u) break;
        IODelay(100);
    }

    const uint32_t far_lo = smmu.read(cb0 + 0x60u);
    const uint32_t far_hi = smmu.read(cb0 + 0x64u);
    const uint32_t fsynr0 = smmu.read(cb0 + 0x68u);
    IOLog("yudi-gmu31: cp8 result ok=%u polls=%u fence=%08x rptr=%u "
          "shadow_rptr=%u wptr=%u\n",
          (unsigned)fence_ok, polls, fval, rptr, srptr,
          gpu.read(0x807u * 4u));
    IOLog("yudi-gmu31: cp8 status rbbm_int0=%08x rbbm_st=%08x rbbm_st3=%08x "
          "sqe_cntl=%08x cp_fault=%08x\n",
          gpu.read(0x201u * 4u), gpu.read(0x210u * 4u),
          gpu.read(0x213u * 4u), gpu.read(0x808u * 4u), cp_fault);
    IOLog("yudi-gmu31: cp8 cb0 fsr=%08x far=%08x:%08x fsynr0=%08x\n",
          fsr, far_hi, far_lo, fsynr0);
    flushStep("cp8-done");

    if (fence_ok) {
        const uint32_t secvid_pre = gpu.read(0xf400u * 4u);
        const uint64_t scratch_iova = fence_iova + 0x20u;
        const uint64_t ts2_iova = fence_iova + 0x30u;
        const uint32_t scratch_val = 0x5a5aa5a5u;
        const uint32_t sentinel2 = 0x87654321u;
        fence_cpu[8] = 0u;
        fence_cpu[12] = 0xdead0002u;

        /* CP_SET_SECURE_MODE(0) -> switch to non-secure mode (per diting). */
        rb_cpu[16] = cp_pm4_type7(0x66u, 1u);
        rb_cpu[17] = 0u;
        /* CP_MEM_WRITE -> real GPU DMA write of scratch_val. */
        rb_cpu[18] = cp_pm4_type7(0x3du, 3u);
        rb_cpu[19] = (uint32_t)scratch_iova;
        rb_cpu[20] = (uint32_t)(scratch_iova >> 32);
        rb_cpu[21] = scratch_val;
        /* CP_EVENT_WRITE -> second fence after non-secure switch + write. */
        rb_cpu[22] = cp_pm4_type7(0x46u, 4u);
        rb_cpu[23] = 0x31u | (1u << 27);
        rb_cpu[24] = (uint32_t)ts2_iova;
        rb_cpu[25] = (uint32_t)(ts2_iova >> 32);
        rb_cpu[26] = sentinel2;
        for (unsigned k = 27u; k < 32u; ++k)
            rb_cpu[k] = cp_pm4_type7(0x10u, 0u); /* CP_NOP pad to 16 dw */

        hfi_cache_civac(rb_cpu + 16u, 64u);
        hfi_cache_civac(fence_cpu, 64u);
        __sync_synchronize();
        IOLog("yudi-gmu31: cp8 ns before wptr=32 secvid_pre=%08x\n",
              secvid_pre);
        flushStep("cp8-ns-before-wptr-32");
        gpu.write(0x807u * 4u, 32u); /* CP_RB_WPTR = 32 */
        __sync_synchronize();

        bool ns_ok = false;
        unsigned polls2 = 0u;
        uint32_t fsr2 = 0u, cp_fault2 = 0u, fval2 = 0u, sval = 0u;
        uint32_t srptr2 = 0u, rptr2 = 0u;
        for (unsigned p = 0u; p < 5000u; ++p) {
            polls2 = p + 1u;
            hfi_cache_civac(fence_cpu, 64u);
            sval = fence_cpu[8];
            fval2 = fence_cpu[12];
            srptr2 = fence_cpu[0];
            rptr2 = gpu.read(0x806u * 4u);
            fsr2 = smmu.read(cb0 + 0x58u);
            cp_fault2 = gpu.read(0x821u * 4u);
            if (fval2 == sentinel2) {
                ns_ok = (sval == scratch_val);
                break;
            }
            if ((fsr2 & 0x80000000u) != 0u || cp_fault2 != 0u) break;
            IODelay(100);
        }
        const uint32_t secvid_post = gpu.read(0xf400u * 4u);
        IOLog("yudi-gmu31: cp8 ns result ok=%u polls=%u secvid=%08x->%08x "
              "scratch=%08x fence2=%08x rptr=%u shadow_rptr=%u wptr=%u\n",
              (unsigned)ns_ok, polls2, secvid_pre, secvid_post, sval, fval2,
              rptr2, srptr2, gpu.read(0x807u * 4u));
        IOLog("yudi-gmu31: cp8 ns status int0=%08x cp_fault=%08x gfsr=%08x "
              "cb0_fsr=%08x\n",
              gpu.read(0x201u * 4u), cp_fault2, smmu.read(0x48u), fsr2);
        flushStep("cp8-ns-done");

        if (ns_ok) {
            /* 1) Check CP always-on timer (0x0980/0x0981, inside kGpuWindowSize;
             *    0x1f888/9 is in the GMU window, outside 0x40000). */
            const uint64_t cpao0 =
                ((uint64_t)gpu.read(0x0981u * 4u) << 32) |
                gpu.read(0x0980u * 4u);
            IODelay(1000);
            const uint64_t cpao1 =
                ((uint64_t)gpu.read(0x0981u * 4u) << 32) |
                gpu.read(0x0980u * 4u);
            IOLog("yudi-gmu31: cp8 timer cpao_delta=%llu cpao=%llx\n",
                  (unsigned long long)(cpao1 - cpao0),
                  (unsigned long long)cpao1);

            /* 2) Real CP_INDIRECT_BUFFER (IB1, opcode 0x3f) smoke test:
             *    IB1 @ fence_iova+0x100 writes 0xdeadbeef -> fence_iova+0x40;
             *    RB writes fence3 0xcafebabe -> fence_iova+0x50. */
            const uint64_t ib_iova = fence_iova + 0x100u;
            const uint64_t ib_dst_iova = fence_iova + 0x40u;
            const uint64_t ts3_iova = fence_iova + 0x50u;
            const uint32_t ib_val = 0xdeadbeefu;
            const uint32_t sentinel3 = 0xcafebabeu;
            uint32_t *ib_cpu = fence_cpu + 0x40u; /* +0x100 bytes */
            fence_cpu[16] = 0u;
            fence_cpu[20] = 0xdead0003u;
            ib_cpu[0] = cp_pm4_type7(0x3du, 3u); /* CP_MEM_WRITE */
            ib_cpu[1] = (uint32_t)ib_dst_iova;
            ib_cpu[2] = (uint32_t)(ib_dst_iova >> 32);
            ib_cpu[3] = ib_val;

            rb_cpu[32] = cp_pm4_type7(0x3fu, 3u); /* CP_INDIRECT_BUFFER */
            rb_cpu[33] = (uint32_t)ib_iova;
            rb_cpu[34] = (uint32_t)(ib_iova >> 32);
            rb_cpu[35] = 4u; /* 4 dwords */
            rb_cpu[36] = cp_pm4_type7(0x46u, 4u); /* CP_EVENT_WRITE */
            rb_cpu[37] = 0x31u | (1u << 27);
            rb_cpu[38] = (uint32_t)ts3_iova;
            rb_cpu[39] = (uint32_t)(ts3_iova >> 32);
            rb_cpu[40] = sentinel3;
            for (unsigned k = 41u; k < 48u; ++k)
                rb_cpu[k] = cp_pm4_type7(0x10u, 0u); /* CP_NOP pad to 16 dw */

            hfi_cache_civac(ib_cpu, 64u);
            hfi_cache_civac(rb_cpu + 32u, 64u);
            hfi_cache_civac(fence_cpu, 128u);
            __sync_synchronize();
            gpu.write(0x807u * 4u, 48u); /* CP_RB_WPTR = 48 */
            __sync_synchronize();

            bool ib_ok = false;
            unsigned polls3 = 0u;
            uint32_t fsr3 = 0u, cp_fault3 = 0u, fval3 = 0u, ib_got = 0u;
            uint32_t srptr3 = 0u, rptr3 = 0u;
            for (unsigned p = 0u; p < 5000u; ++p) {
                polls3 = p + 1u;
                hfi_cache_civac(fence_cpu, 128u);
                ib_got = fence_cpu[16];
                fval3 = fence_cpu[20];
                srptr3 = fence_cpu[0];
                rptr3 = gpu.read(0x806u * 4u);
                fsr3 = smmu.read(cb0 + 0x58u);
                cp_fault3 = gpu.read(0x821u * 4u);
                if (fval3 == sentinel3) {
                    ib_ok = (ib_got == ib_val);
                    break;
                }
                if ((fsr3 & 0x80000000u) != 0u || cp_fault3 != 0u) break;
                IODelay(100);
            }
            IOLog("yudi-gmu31: cp8 ib1 result ok=%u polls=%u ib_val=%08x "
                  "fence3=%08x rptr=%u shadow_rptr=%u wptr=%u\n",
                  (unsigned)ib_ok, polls3, ib_got, fval3, rptr3, srptr3,
                  gpu.read(0x807u * 4u));
            IOLog("yudi-gmu31: cp8 ib1 status int0=%08x cp_int=%08x "
                  "cp_fault=%08x gfsr=%08x cb0_fsr=%08x far=%08x:%08x "
                  "fsynr0=%08x\n",
                  gpu.read(0x201u * 4u), gpu.read(0x823u * 4u), cp_fault3,
                  smmu.read(0x48u), fsr3, smmu.read(cb0 + 0x64u),
                  smmu.read(cb0 + 0x60u), smmu.read(cb0 + 0x68u));
            flushStep("cp8-ib1-done");

            if (ib_ok) {
                /* Retain live Adreno 730 state for reusable IB1 submissions
                 * (next step: IOUserClient / Metal command buffer queue). */
                static uint32_t g_rt_wptr = 48u;
                static uint32_t g_rt_fence = 0u;
                const uint32_t rb_dwords = 8192u;
                const uint64_t rt_ts_iova = fence_iova + 0x58u;
                const uint64_t rt_ib_iova = fence_iova + 0x200u;
                const uint64_t rt_dst_base = fence_iova + 0x60u;
                uint32_t *rt_ib_cpu = fence_cpu + 0x80u; /* +0x200 bytes */
                bool batch_ok = true;
                bool rt_poisoned = false;
                unsigned total_polls = 0u;
                uint32_t last_fsr = 0u, last_fault = 0u, last_rptr = 0u;
                for (uint32_t i = 1u; i <= 4u && !rt_poisoned; ++i) {
                    const uint32_t want = 0xa0000000u | i;
                    const uint32_t fence_seq = ++g_rt_fence;
                    const uint64_t dst_iova = rt_dst_base + (uint64_t)(i - 1u) * 4u;
                    fence_cpu[24u + (i - 1u)] = 0u;
                    fence_cpu[22u] = 0u;

                    rt_ib_cpu[0] = cp_pm4_type7(0x3du, 3u); /* CP_MEM_WRITE */
                    rt_ib_cpu[1] = (uint32_t)dst_iova;
                    rt_ib_cpu[2] = (uint32_t)(dst_iova >> 32);
                    rt_ib_cpu[3] = want;

                    const uint32_t slot = g_rt_wptr;
                    rb_cpu[slot + 0u] = cp_pm4_type7(0x3fu, 3u);
                    rb_cpu[slot + 1u] = (uint32_t)rt_ib_iova;
                    rb_cpu[slot + 2u] = (uint32_t)(rt_ib_iova >> 32);
                    rb_cpu[slot + 3u] = 4u;
                    rb_cpu[slot + 4u] = cp_pm4_type7(0x46u, 4u);
                    rb_cpu[slot + 5u] = 0x31u | (1u << 27);
                    rb_cpu[slot + 6u] = (uint32_t)rt_ts_iova;
                    rb_cpu[slot + 7u] = (uint32_t)(rt_ts_iova >> 32);
                    rb_cpu[slot + 8u] = fence_seq;
                    for (unsigned k = 9u; k < 16u; ++k)
                        rb_cpu[slot + k] = cp_pm4_type7(0x10u, 0u);

                    hfi_cache_civac(rt_ib_cpu, 64u);
                    hfi_cache_civac(rb_cpu + slot, 64u);
                    hfi_cache_civac(fence_cpu, 192u);
                    __sync_synchronize();
                    g_rt_wptr = (slot + 16u) % rb_dwords;
                    gpu.write(0x807u * 4u, g_rt_wptr);
                    __sync_synchronize();

                    bool done = false;
                    for (unsigned p = 0u; p < 5000u; ++p) {
                        ++total_polls;
                        hfi_cache_civac(fence_cpu, 192u);
                        last_rptr = gpu.read(0x806u * 4u);
                        last_fsr = smmu.read(cb0 + 0x58u);
                        last_fault = gpu.read(0x821u * 4u);
                        if (fence_cpu[22u] == fence_seq) {
                            done = (fence_cpu[24u + (i - 1u)] == want);
                            break;
                        }
                        if ((last_fsr & 0x80000000u) != 0u ||
                            last_fault != 0u) {
                            rt_poisoned = true;
                            break;
                        }
                        IODelay(100);
                    }
                    if (!done) {
                        batch_ok = false;
                        rt_poisoned = true;
                    }
                }
                IOLog("yudi-gmu31: cp8 rt4 ok=%u poisoned=%u seq=%u polls=%u "
                      "vals=%08x,%08x,%08x,%08x rptr=%u wptr=%u fsr=%08x "
                      "fault=%08x\n",
                      (unsigned)batch_ok, (unsigned)rt_poisoned, g_rt_fence,
                      total_polls, fence_cpu[24u], fence_cpu[25u],
                      fence_cpu[26u], fence_cpu[27u], last_rptr, g_rt_wptr,
                      last_fsr, last_fault);
                flushStep("cp8-rt4-done");
                if (batch_ok && !rt_poisoned) {
                    /* Intentionally keep GPU & SMMU mappings resident. */
                    return;
                }
            }
        }
    }

    gpu.map->release();
    smmu.map->release();
}

static uint16_t hfi_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t hfi_le32(const uint8_t *p)
{
    return (uint32_t)hfi_le16(p) | ((uint32_t)hfi_le16(p + 2) << 16);
}

static bool hfi_name_is(const uint8_t *p, const char *name)
{
    bool end = false;
    for (unsigned i = 0; i < 8u; ++i) {
        unsigned char c = end ? 0u : (unsigned char)name[i];
        if (!c) end = true;
        if (p[i] != c) return false;
    }
    return true;
}

struct HfiRes {
    uint32_t addr;
    const uint8_t *aux;
    size_t len;
};

static unsigned hfi_rail_count(const HfiRes *r)
{
    if (!r->aux || !r->len || (r->len & 1u) || r->len > 512u ||
        !r->addr || (r->addr & 3u) || ((r->addr >> 16) & 7u) != 3u ||
        hfi_le16(r->aux) != 0u)
        return 0u;
    unsigned n = (unsigned)r->len / 2u, active = n;
    uint16_t prev = 0u;
    for (unsigned i = 1u; i < n; ++i) {
        uint16_t lvl = hfi_le16(r->aux + 2u * i);
        if (!lvl) {
            if (active == n) active = i;
        } else if (active != n || lvl < prev) {
            return 0u;
        }
        prev = lvl;
    }
    return active > 1u ? active : 0u;
}

static bool hfi_index_for(const HfiRes *r, unsigned count, uint32_t level,
                          unsigned *out)
{
    for (unsigned i = 0u; i < count; ++i) {
        if (hfi_le16(r->aux + 2u * i) >= level) {
            *out = i;
            return true;
        }
    }
    return false;
}

static bool hfi_arc_vote(const HfiRes *pri, unsigned pn, const HfiRes *sec,
                         unsigned sn, uint32_t level, uint32_t *out)
{
    unsigned p = 0u, s = 0u;
    if (!hfi_index_for(pri, pn, level, &p)) return false;
    uint32_t actual = hfi_le16(pri->aux + 2u * p);
    if (!hfi_index_for(sec, sn, actual, &s)) s = sn - 1u;
    *out = (actual << 16) | (s << 8) | p;
    return true;
}

static bool hfi_bcm_vote(const HfiRes *r, uint32_t kbps, unsigned width,
                         bool fixed, bool commit, uint32_t *out)
{
    if (!r->aux || r->len != 8u || !r->addr || (r->addr & 3u) ||
        ((r->addr >> 16) & 7u) != 5u || r->aux[7] != 0u)
        return false;
    uint32_t unit = hfi_le32(r->aux);
    unsigned conn = hfi_le16(r->aux + 4u);
    if (!fixed && (!unit || !conn || !width)) return false;
    uint32_t word = commit ? 0x40000000u : 0u;
    if (kbps != 0u) {
        uint64_t peak = fixed ? 8ull
                              : ((uint64_t)kbps * conn / width) * 1000ull / unit;
        if (!peak) peak = 1u;
        if (peak > 0x3fffu) peak = 0x3fffu;
        word |= 0x20000000u | (uint32_t)peak;
    }
    *out = word;
    return true;
}

static int build_gen7_power_tables(const uint8_t *db, uint32_t db_len,
                                   uint32_t perf[58], uint32_t bw[159],
                                   uint32_t *gpu_idx, uint32_t *bus_idx)
{
    static const struct {
        uint32_t hz, level, cx_level;
        unsigned bus;
    } kOpps[13] = {
        {0x35a4e900u, 0x1a0u, 0x1a0u, 0xbu},
        {0x33611380u, 0x180u, 0x180u, 0xbu},
        {0x3093e9c0u, 0x140u, 0x140u, 0xbu},
        {0x2d98f940u, 0x100u, 0x100u, 0xau},
        {0x2a51bd80u, 0x0e0u, 0x100u, 0xau},
        {0x2671eb40u, 0x0c0u, 0x0c0u, 0x8u},
        {0x22921900u, 0x090u, 0x0c0u, 0x8u},
        {0x1eb246c0u, 0x080u, 0x080u, 0x6u},
        {0x1a2a9bc0u, 0x060u, 0x080u, 0x6u},
        {0x15b23300u, 0x050u, 0x080u, 0x3u},
        {0x134fd900u, 0x040u, 0x040u, 0x2u},
        {0x10fcc140u, 0x038u, 0x040u, 0x2u},
        {0x0d1cef00u, 0x030u, 0x040u, 0x2u},
    };
    static const uint32_t kDdrBw[12] = {
        0u, 781250u, 1761718u, 2136718u, 2660156u, 3000000u,
        6074218u, 6671875u, 8171875u, 10687500u, 12484375u, 13085937u
    };
    static const char *const kNames[7] = {
        "gfx.lvl", "mx.lvl", "cx.lvl", "SH0", "MC0", "ACV", "CN0"
    };
    if (!db || db_len != 0x20000u) return -1;
    if (!hfi_le32(db) || hfi_le32(db + 4) != 0x0c0330dbu) return -2;

    size_t headers[8] = {}, sizes[8] = {}, aux[8] = {};
    unsigned rows = 0u;
    for (unsigned i = 0u; i < 8u; ++i) {
        const uint8_t *r = db + 8u + 16u * i;
        if (!hfi_le16(r)) break;
        headers[i] = 144u + hfi_le16(r + 2u);
        sizes[i] = (size_t)hfi_le16(r + 6u) * 24u;
        aux[i] = 144u + hfi_le16(r + 4u);
        if (headers[i] > db_len || sizes[i] > db_len - headers[i] ||
            aux[i] > db_len)
            return -3;
        ++rows;
    }
    HfiRes res[7] = {};
    unsigned seen = 0u;
    for (unsigned i = 0u; i < rows; ++i) {
        unsigned slave = hfi_le16(db + 8u + 16u * i);
        for (size_t at = headers[i]; at < headers[i] + sizes[i]; at += 24u) {
            const uint8_t *e = db + at;
            for (unsigned n = 0u; n < 7u; ++n) {
                if (!hfi_name_is(e, kNames[n])) continue;
                if (seen & (1u << n)) return -4;
                uint32_t addr = hfi_le32(e + 16u);
                size_t len = hfi_le16(e + 20u);
                size_t start = aux[i] + hfi_le16(e + 22u);
                if (!addr || (addr & 3u) || ((addr >> 16) & 7u) != slave ||
                    slave != (n < 3u ? 3u : 5u) || !len || start > db_len ||
                    len > db_len - start)
                    return -5;
                res[n] = {addr, db + start, len};
                seen |= 1u << n;
            }
        }
    }
    if (seen != 0x7fu) return -6;
    unsigned gn = hfi_rail_count(&res[0]);
    unsigned mn = hfi_rail_count(&res[1]);
    unsigned cn = hfi_rail_count(&res[2]);
    if (!gn || !mn || !cn) return -7;

    memset(perf, 0, 58u * sizeof(uint32_t));
    memset(bw, 0, 159u * sizeof(uint32_t));
    perf[0] = 14u;
    perf[1] = 3u;
    for (unsigned i = 0u; i < 14u; ++i) {
        uint32_t v = 0u;
        unsigned ci = 0u;
        uint32_t lvl = i ? kOpps[13u - i].level : 0u;
        uint32_t cxl = i ? kOpps[13u - i].cx_level : 0u;
        if (!hfi_arc_vote(&res[0], gn, &res[1], mn, lvl, &v) ||
            !hfi_index_for(&res[2], cn, cxl, &ci))
            return -8;
        perf[2u + 3u * i] = v;
        perf[3u + 3u * i] = ci;
        perf[4u + 3u * i] = i ? (kOpps[13u - i].hz / 1000u) : 0u;
    }
    const uint32_t gmu_hz[3] = {0u, 200000000u, 500000000u};
    const uint32_t gmu_lvl[3] = {0u, 64u, 128u};
    for (unsigned i = 0u; i < 3u; ++i) {
        uint32_t v = 0u;
        if (!hfi_arc_vote(&res[2], cn, &res[1], mn, gmu_lvl[i], &v)) return -9;
        perf[50u + 2u * i] = v;
        perf[51u + 2u * i] = gmu_hz[i] / 1000u;
    }

    const HfiRes *ddr[3] = {&res[3], &res[4], &res[5]};
    const unsigned widths[3] = {16u, 4u, 0u};
    bw[0] = 12u;
    bw[1] = 1u;
    bw[2] = 3u;
    bw[3] = 1u;
    bw[5] = res[6].addr;
    for (unsigned i = 0u; i < 2u; ++i) {
        if (!hfi_bcm_vote(&res[6], i ? 100u : 0u, 4u, false, true,
                          &bw[11u + 6u * i]))
            return -10;
    }
    for (unsigned j = 0u; j < 3u; ++j) {
        bool commit = (j == 2u) || (ddr[j]->aux[6] != ddr[j + 1u]->aux[6]);
        if (commit) bw[4] |= 1u << j;
        bw[23u + j] = ddr[j]->addr;
        for (unsigned i = 0u; i < 12u; ++i) {
            if (!hfi_bcm_vote(ddr[j], kDdrBw[i], widths[j], j == 2u, commit,
                              &bw[31u + 8u * i + j]))
                return -11;
        }
    }
    /* yudi FDT initial_pwrlevel = 11 (bus_min = 1, 781250 KB/s). */
    *gpu_idx = 13u - 11u;
    *bus_idx = 1u;
    return 0;
}

static int hfi_send_and_ack(Mapping *gmu, uint8_t *hfi_cpu, YudiHfiTable *tbl,
                            uint32_t *cmd_q, uint32_t *msg_q, unsigned id,
                            const uint32_t *payload, unsigned payload_dw,
                            unsigned seq, const char *tag)
{
    uint32_t cmd[164] = {};
    if (payload_dw > 160u) return -1;
    uint32_t hdr = 0u;
    if (yudi_hfi_msg_header(id, (payload_dw + 1u) * 4u,
                            YUDI_HFI_MSG_TYPE_CMD, seq, &hdr))
        return -2;
    cmd[0] = hdr;
    for (unsigned i = 0u; i < payload_dw; ++i) cmd[1u + i] = payload[i];
    hfi_cache_civac(hfi_cpu, YUDI_HFI_MEM_BYTES);
    int wrc = yudi_hfi_ring_write(&tbl->qhdr[0], cmd_q, cmd, payload_dw + 1u);
    hfi_cache_civac(hfi_cpu, YUDI_HFI_MEM_BYTES);
    IOLog("yudi-gmu31: hfi tx %s hdr=%08x wrc=%d q0_rd=%u q0_wr=%u\n",
          tag, hdr, wrc, tbl->qhdr[0].read_index, tbl->qhdr[0].write_index);
    flushStep(tag);
    if (wrc != YUDI_HFI_RING_OK) return wrc;
    gmu->write(0x1f994u * 4u - 0x68000u, 1u);
    __sync_synchronize();
    uint32_t ack[16] = {};
    unsigned ack_dw = 0u;
    int rrc = YUDI_HFI_RING_EMPTY;
    unsigned hpolls = 0u;
    for (unsigned p = 0u; p < 5000u; ++p) {
        IODelay(100);
        hfi_cache_civac(hfi_cpu, YUDI_HFI_MEM_BYTES);
        hpolls = p + 1u;
        rrc = yudi_hfi_ring_read(&tbl->qhdr[1], msg_q, ack, 16u, &ack_dw);
        if (rrc != YUDI_HFI_RING_EMPTY) break;
    }
    YudiHfiGen7Ack parsed = {};
    int prc = (rrc == YUDI_HFI_RING_OK)
                  ? yudi_hfi_gen7_ack_parse(ack, ack_dw, hdr, &parsed)
                  : -99;
    IOLog("yudi-gmu31: hfi rx %s rrc=%d parse=%d polls=%u dw=%u "
          "ack=%08x,%08x,%08x,%08x result=%u gmu_st=%08x q0_rd=%u q1=%u/%u\n",
          tag, rrc, prc, hpolls, ack_dw, ack[0], ack[1], ack[2], ack[3],
          (unsigned)parsed.result, parsed.gmu_status,
          tbl->qhdr[0].read_index, tbl->qhdr[1].read_index,
          tbl->qhdr[1].write_index);
    flushStep(tag);
    if (rrc != YUDI_HFI_RING_OK || prc != YUDI_HFI_GEN7_ACK_OK) return -10;
    return parsed.result == YUDI_HFI_GMU_SUCCESS ? 0 : (int)parsed.result;
}

extern "C" void yudi_gmu31_smmu_boot_once(void)
{
    static bool sDone = false;
    static Stage22Session sSession;
    int wanted = 0;

    if (sDone) return;
    if (!PE_parse_boot_argn("yudi-gmu31-smmu", &wanted, sizeof(wanted)) ||
        wanted < 1 || wanted > 9)
        return;
    sDone = true;

    Mapping cc;
    if (!cc.mapWindow(kGpuCcBase, kGpuCcSize, false)) {
        IOLog("yudi-gmu31: smmu: gpucc map failed\n");
        YudiGmu31SmmuReadyFacts facts = {
            YUDI_GMU31_SMMU_READY_VERSION,
            (uint32_t)sizeof(YudiGmu31SmmuReadyFacts),
            0u, 0u, 0u, 0u, 0u, -1,
        };
        YudiGmu31SmmuReadyResult sres = {};
        int src = yudi_gmu31_smmu_ready_submit(&facts, &sres);
        IOLog("yudi-gmu31: smmu-ready: rc=%d fail=0x%02x report=%u\n",
              src, (unsigned)sres.fail_mask, (unsigned)sres.report);
        return;
    }

    YudiMmio cc_io = ops(&cc);
    bool keep_cx = false;
    if (wanted == 1) {
        kern_return_t kr = runStage21Context(&cc_io, &keep_cx, &sSession);
        cc.map->release();

        const uint32_t ok = (kr == KERN_SUCCESS && sSession.ready) ? 1u : 0u;
        YudiGmu31SmmuReadyFacts facts = {
            YUDI_GMU31_SMMU_READY_VERSION,
            (uint32_t)sizeof(YudiGmu31SmmuReadyFacts),
            ok,
            ok,
            ok,
            (ok != 0u && sSession.plan.root_physical != 0u) ? 1u : 0u,
            0u,
            ok != 0u ? 0 : -1,
        };
        YudiGmu31SmmuReadyResult sres = {};
        int src = yudi_gmu31_smmu_ready_submit(&facts, &sres);
        IOLog("yudi-gmu31: smmu-ready: kr=%d ready=%u keep_cx=%u pa=%llx "
              "rc=%d fail=0x%02x report=%u\n",
              (int)kr, (unsigned)sSession.ready, (unsigned)keep_cx,
              (unsigned long long)sSession.plan.root_physical,
              src, (unsigned)sres.fail_mask, (unsigned)sres.report);
        return;
    }

    /* wanted == 2..6: full stage23 prepare while keeping CM3 in reset. */
    Stage22Session *prep_session = nullptr;
    kern_return_t kr = runStage23Prepare(&cc_io, &keep_cx, &prep_session);
    cc.map->release();
    const uint32_t ok = (kr == KERN_SUCCESS) ? 1u : 0u;
    YudiGmu31SmmuReadyFacts sfacts = {
        YUDI_GMU31_SMMU_READY_VERSION,
        (uint32_t)sizeof(YudiGmu31SmmuReadyFacts),
        ok, ok, ok, ok, 0u, ok != 0u ? 0 : -1,
    };
    YudiGmu31SmmuReadyResult sres = {};
    int src = yudi_gmu31_smmu_ready_submit(&sfacts, &sres);
    IOLog("yudi-gmu31: smmu-ready: mode=%s kr=%d keep_cx=%u "
          "rc=%d fail=0x%02x report=%u\n",
          wanted >= 4 ? "hfi-handshake" : (wanted == 3 ? "stage6b" : "prepare23"),
          (int)kr, (unsigned)keep_cx,
          src, (unsigned)sres.fail_mask, (unsigned)sres.report);

    uint32_t cm3_ok = 0u;
    uint32_t hfi_ok = 0u;
    int32_t prep_err = ok != 0u ? 0 : -1;

    if (wanted >= 3 && ok != 0u) {
        const uint32_t pre = yudi_gmu31_ready_mask();
        if ((pre & YUDI_GMU31_PREPARE_PREREQ_MASK) !=
            YUDI_GMU31_PREPARE_PREREQ_MASK) {
            IOLog("yudi-gmu31: stage6b refused prereq=0x%x want=0x%x; "
                  "no CM3/HFI write\n",
                  (unsigned)pre, (unsigned)YUDI_GMU31_PREPARE_PREREQ_MASK);
            prep_err = -2;
        } else {
            Mapping gmu;
            uint32_t off_reset = 0, off_fw = 0, off_hfi_init = 0, off_hfi_st = 0;
            if (!gmu.mapWindow(kGmuWindowBase, kGmuWindowSize, false) ||
                yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                             YUDI_GMU_CM3_SYSRESET,
                                             &off_reset) ||
                yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                             YUDI_GMU_CM3_FW_INIT_RESULT,
                                             &off_fw) ||
                yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                             YUDI_GMU_HFI_CTRL_INIT,
                                             &off_hfi_init) ||
                yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                             YUDI_GMU_HFI_CTRL_STATUS,
                                             &off_hfi_st)) {
                IOLog("yudi-gmu31: stage6b gmu map/offset failed; "
                      "no CM3/HFI write\n");
                if (gmu.map) gmu.map->release();
                prep_err = -3;
            } else {
                uint32_t r_reset = gmu.read(off_reset);
                uint32_t r_fw = gmu.read(off_fw);
                uint32_t r_hfi_init = gmu.read(off_hfi_init);
                uint32_t r_hfi_st = gmu.read(off_hfi_st);
                IOLog("yudi-gmu31: stage6b pre reset=%08x fw_init=%08x "
                      "hfi_init=%08x hfi_st=%08x\n",
                      r_reset, r_fw, r_hfi_init, r_hfi_st);
                flushStep("stage6b-pre-read");
                if (r_reset != 1u || r_fw != 0u || r_hfi_init != 0u) {
                    IOLog("yudi-gmu31: stage6b unexpected pre-state; "
                          "no CM3/HFI write\n");
                    prep_err = -4;
                } else {
                    IOLog("yudi-gmu31: stage6b release CM3_SYSRESET=0\n");
                    flushStep("stage6b-cm3-release");
                    gmu.write(off_reset, 0u);
                    __sync_synchronize();
                    uint32_t fw_val = 0u;
                    unsigned fw_polls = 0u;
                    for (unsigned i = 0; i < 1000u; ++i) {
                        IODelay(100);
                        fw_val = gmu.read(off_fw);
                        fw_polls = i + 1u;
                        if ((fw_val & 0x1ffu) == 0x100u) {
                            cm3_ok = 1u;
                            break;
                        }
                    }
                    IOLog("yudi-gmu31: stage6b cm3=%u fw_init=%08x polls=%u "
                          "reset_after=%08x\n",
                          (unsigned)cm3_ok, fw_val, fw_polls,
                          gmu.read(off_reset));
                    flushStep("stage6b-cm3-result");
                    if (cm3_ok == 0u) {
                        uint32_t off_g8 = 0, off_g9 = 0, off_g10 = 0;
                        uint32_t g8 = 0xdeadbeefu, g9 = 0xdeadbeefu;
                        uint32_t g10 = 0xdeadbeefu;
                        if (!yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                                          YUDI_GMU_GENERAL_8,
                                                          &off_g8))
                            g8 = gmu.read(off_g8);
                        if (!yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                                          YUDI_GMU_GENERAL_9,
                                                          &off_g9))
                            g9 = gmu.read(off_g9);
                        if (!yudi_gmu_platform_reg_offset(YUDI_GMU_WINDOW_GMU,
                                                          YUDI_GMU_GENERAL_10,
                                                          &off_g10))
                            g10 = gmu.read(off_g10);
                        IOLog("yudi-gmu31: stage6b diag gmu hfi_init=%08x "
                              "hfi_st=%08x g8=%08x g9=%08x g10=%08x\n",
                              gmu.read(off_hfi_init), gmu.read(off_hfi_st),
                              g8, g9, g10);
                        Mapping smmu_ro;
                        if (smmu_ro.mapWindow(YUDI_SMMU_BASE,
                                              YUDI_SMMU_WINDOW_BYTES, true)) {
                            const uint32_t cb2 = 0x22000u;
                            IOLog("yudi-gmu31: stage6b diag smmu sgfsr=%08x "
                                  "synr0=%08x synr1=%08x smr0=%08x s2cr0=%08x "
                                  "cb2_sctlr=%08x cb2_fsr=%08x "
                                  "cb2_far=%08x%08x\n",
                                  smmu_ro.read(YUDI_SMMU_GR0_SGFSR),
                                  smmu_ro.read(YUDI_SMMU_GR0_SGFSYNR0),
                                  smmu_ro.read(YUDI_SMMU_GR0_SGFSYNR1),
                                  smmu_ro.read(YUDI_SMMU_GR0_SMR(0)),
                                  smmu_ro.read(YUDI_SMMU_GR0_S2CR(0)),
                                  smmu_ro.read(cb2 + YUDI_SMMU_CB_SCTLR),
                                  smmu_ro.read(cb2 + YUDI_SMMU_CB_FSR),
                                  smmu_ro.read(cb2 + YUDI_SMMU_CB_FAR_HI),
                                  smmu_ro.read(cb2 + YUDI_SMMU_CB_FAR_LO));
                            smmu_ro.map->release();
                        }
                        Mapping cc_ro;
                        if (cc_ro.mapWindow(kGpuCcBase, kGpuCcSize, true)) {
                            IOLog("yudi-gmu31: stage6b diag cc 9108=%08x "
                                  "911c=%08x 913c=%08x 9144=%08x 9148=%08x "
                                  "9150=%08x 9318=%08x 931c=%08x 93ec=%08x "
                                  "93f0=%08x 9534=%08x 953c=%08x\n",
                                  cc_ro.read(0x9108u), cc_ro.read(0x911cu),
                                  cc_ro.read(0x913cu), cc_ro.read(0x9144u),
                                  cc_ro.read(0x9148u), cc_ro.read(0x9150u),
                                  cc_ro.read(0x9318u), cc_ro.read(0x931cu),
                                  cc_ro.read(0x93ecu), cc_ro.read(0x93f0u),
                                  cc_ro.read(0x9534u), cc_ro.read(0x953cu));
                            cc_ro.map->release();
                        }
                        flushStep("stage6b-post-diag");
                    }
                    if (cm3_ok != 0u) {
                        IOLog("yudi-gmu31: stage6b write HFI_CTRL_INIT=1\n");
                        flushStep("stage6b-hfi-init");
                        gmu.write(off_hfi_init, 1u);
                        __sync_synchronize();
                        uint32_t hfi_val = 0u;
                        unsigned hfi_polls = 0u;
                        for (unsigned i = 0; i < 1000u; ++i) {
                            IODelay(100);
                            hfi_val = gmu.read(off_hfi_st);
                            hfi_polls = i + 1u;
                            if ((hfi_val & 0x1u) == 0x1u) {
                                hfi_ok = 1u;
                                break;
                            }
                        }
                        IOLog("yudi-gmu31: stage6b hfi=%u hfi_st=%08x polls=%u "
                              "hfi_init_after=%08x\n",
                              (unsigned)hfi_ok, hfi_val, hfi_polls,
                              gmu.read(off_hfi_init));
                        flushStep("stage6b-hfi-result");

                        if (wanted >= 4 && hfi_ok != 0u &&
                            prep_session && prep_session->memory.mapping) {
                            const YudiGmuMemoryBlock *hfi_blk = nullptr;
                            for (size_t i = 0;
                                 i < prep_session->plan.block_count; ++i) {
                                if (prep_session->plan.blocks[i].region ==
                                    YUDI_GMU_MEMORY_HFI) {
                                    hfi_blk = &prep_session->plan.blocks[i];
                                    break;
                                }
                            }
                            const uint32_t core_ver = gmu.read(
                                (0x1c400u + 0xff8u) * 4u - 0x68000u);
                            const uint32_t hfi_ver = gmu.read(
                                (0x1c400u + 0xffcu) * 4u - 0x68000u);
                            IOLog("yudi-gmu31: hfi fw_ver core=%08x hfi=%08x\n",
                                  core_ver, hfi_ver);
                            if (hfi_blk) {
                                uint8_t *hfi_cpu =
                                    static_cast<uint8_t *>(
                                        prep_session->memory.mapping) +
                                    (hfi_blk->physical -
                                     prep_session->memory.physical);
                                auto *tbl =
                                    reinterpret_cast<YudiHfiTable *>(hfi_cpu);
                                auto *cmd_q = reinterpret_cast<uint32_t *>(
                                    hfi_cpu + YUDI_HFI_QUEUE0_OFFSET);
                                auto *msg_q = reinterpret_cast<uint32_t *>(
                                    hfi_cpu + YUDI_HFI_QUEUE0_OFFSET +
                                    YUDI_HFI_QUEUE_SIZE);
                                const uint32_t ifpc_off[3] = {
                                    YUDI_HFI_FEATURE_IFPC, 0u, 0u};
                                int hrc = hfi_send_and_ack(
                                    &gmu, hfi_cpu, tbl, cmd_q, msg_q,
                                    YUDI_HFI_MSG_FEATURE_CTRL, ifpc_off, 3u,
                                    1u, "feature-ifpc");
                                if (wanted >= 5 && hrc == 0) {
                                    YudiIccTopology topo = {};
                                    const uint8_t *db = nullptr;
                                    uint32_t db_len = 0u;
                                    int drc =
                                        yudi_icc_release_xnu_platform_read(
                                            &topo, &db, &db_len);
                                    static uint32_t perf[58];
                                    static uint32_t bw[159];
                                    uint32_t gpu_idx = 0u, bus_idx = 0u;
                                    int trc =
                                        (drc == 0)
                                            ? build_gen7_power_tables(
                                                  db, db_len, perf, bw,
                                                  &gpu_idx, &bus_idx)
                                            : -100;
                                    IOLog("yudi-gmu31: hfi tables drc=%d "
                                          "len=%u trc=%d gpu_idx=%u "
                                          "bus_idx=%u\n",
                                          drc, (unsigned)db_len, trc,
                                          gpu_idx, bus_idx);
                                    if (trc == 0) {
                                        hrc = hfi_send_and_ack(
                                            &gmu, hfi_cpu, tbl, cmd_q, msg_q,
                                            YUDI_HFI_MSG_PERF_TBL, perf, 58u,
                                            2u, "perf-tbl");
                                    }
                                    if (trc == 0 && hrc == 0) {
                                        hrc = hfi_send_and_ack(
                                            &gmu, hfi_cpu, tbl, cmd_q, msg_q,
                                            YUDI_HFI_MSG_BW_VOTE_TBL, bw, 159u,
                                            3u, "bw-tbl");
                                    }
                                    if (trc == 0 && hrc == 0) {
                                        const uint32_t core_start = 0u;
                                        hrc = hfi_send_and_ack(
                                            &gmu, hfi_cpu, tbl, cmd_q, msg_q,
                                            YUDI_HFI_MSG_CORE_FW_START,
                                            &core_start, 1u, 4u,
                                            "core-fw-start");
                                    }
                                    if (trc == 0 && hrc == 0) {
                                        const uint32_t vote[3] = {
                                            1u, gpu_idx, bus_idx};
                                        hrc = hfi_send_and_ack(
                                            &gmu, hfi_cpu, tbl, cmd_q, msg_q,
                                            YUDI_HFI_MSG_GX_BW_PERF_VOTE, vote,
                                            3u, 5u, "gx-vote");
                                    }
                                    IOLog("yudi-gmu31: hfi boot-seq rc=%d "
                                          "trc=%d\n",
                                          hrc, trc);
                                    if (wanted >= 6 && trc == 0 && hrc == 0) {
                                        /* Mesa a6xx_gmu.xml:
                                         *   GMU_GMU2HOST_INTR_CLR  = 0x1f991
                                         *   GMU_GMU2HOST_INTR_INFO = 0x1f992
                                         *   GMU_HOST2GMU_INTR_SET  = 0x1f994 */
                                        const uint32_t off_clr =
                                            0x1f991u * 4u - 0x68000u;
                                        const uint32_t off_info =
                                            0x1f992u * 4u - 0x68000u;
                                        const uint32_t off_set =
                                            0x1f994u * 4u - 0x68000u;
                                        uint32_t gx_before = 0xdeadbeefu;
                                        uint32_t gx_after = 0xdeadbeefu;
                                        Mapping cc_gx;
                                        if (cc_gx.mapWindow(kGpuCcBase,
                                                            kGpuCcSize, true)) {
                                            gx_before = cc_gx.read(0x905cu);
                                            cc_gx.map->release();
                                        }
                                        gmu.write(off_clr, 1u << 31);
                                        __sync_synchronize();
                                        uint32_t info_pre = gmu.read(off_info);
                                        IOLog("yudi-gmu31: oob-gpu pre "
                                              "info=%08x gx_gdscr=%08x\n",
                                              info_pre, gx_before);
                                        flushStep("oob-gpu-pre");
                                        if ((info_pre & (1u << 31)) == 0u) {
                                            gmu.write(off_set, 1u << 30);
                                            __sync_synchronize();
                                            uint32_t info = 0u;
                                            unsigned opolls = 0u;
                                            bool oob_ok = false;
                                            for (unsigned p = 0u; p < 5000u;
                                                 ++p) {
                                                info = gmu.read(off_info);
                                                opolls = p + 1u;
                                                if (info & (1u << 31)) {
                                                    oob_ok = true;
                                                    break;
                                                }
                                                IODelay(100);
                                            }
                                            if (oob_ok) {
                                                gmu.write(off_clr, 1u << 31);
                                                __sync_synchronize();
                                            }
                                            IOLog("yudi-gmu31: oob-gpu ok=%u "
                                                  "info=%08x polls=%u\n",
                                                  (unsigned)oob_ok, info,
                                                  opolls);
                                            flushStep("oob-gpu-ack");
                                            if (oob_ok) {
                                                int src_st = hfi_send_and_ack(
                                                    &gmu, hfi_cpu, tbl, cmd_q,
                                                    msg_q, YUDI_HFI_MSG_START,
                                                    nullptr, 0u, 6u,
                                                    "hfi-start");
                                                Mapping cc_gx2;
                                                if (cc_gx2.mapWindow(
                                                        kGpuCcBase, kGpuCcSize,
                                                        true)) {
                                                    gx_after =
                                                        cc_gx2.read(0x905cu);
                                                    cc_gx2.map->release();
                                                }
                                                IOLog("yudi-gmu31: gx-power "
                                                      "start_rc=%d "
                                                      "gx_before=%08x "
                                                      "gx_after=%08x\n",
                                                      src_st, gx_before,
                                                      gx_after);
                                                flushStep("gx-power-after");
                                                if (wanted == 7 &&
                                                    src_st == 0 &&
                                                    (gx_after & (1u << 31)) !=
                                                        0u) {
                                                    const uint64_t sqe_sz =
                                                        native_adreno_sqe_firmware_image_size;
                                                    uint32_t sqe_hdr = 0u;
                                                    if (sqe_sz >= 4u) {
                                                        sqe_hdr =
                                                            (uint32_t)native_adreno_sqe_firmware_image[0] |
                                                            ((uint32_t)native_adreno_sqe_firmware_image[1] << 8) |
                                                            ((uint32_t)native_adreno_sqe_firmware_image[2] << 16) |
                                                            ((uint32_t)native_adreno_sqe_firmware_image[3] << 24);
                                                    }
                                                    IOLog("yudi-gmu31: cp-diag "
                                                          "sqe_bytes=%llu "
                                                          "sqe_hdr=%08x\n",
                                                          (unsigned long long)sqe_sz,
                                                          sqe_hdr);
                                                    Mapping gpu_ro;
                                                    if (gpu_ro.mapWindow(
                                                            kGpuWindowBase,
                                                            kGpuWindowSize,
                                                            true)) {
                                                        IOLog("yudi-gmu31: "
                                                              "cp-diag rbbm "
                                                              "int0=%08x "
                                                              "st=%08x "
                                                              "st3=%08x\n",
                                                              gpu_ro.read(0x201u * 4u),
                                                              gpu_ro.read(0x210u * 4u),
                                                              gpu_ro.read(0x213u * 4u));
                                                        IOLog("yudi-gmu31: "
                                                              "cp-diag rb "
                                                              "base=%08x:%08x "
                                                              "cntl=%08x "
                                                              "rptr_addr=%08x:%08x "
                                                              "rptr=%08x "
                                                              "wptr=%08x\n",
                                                              gpu_ro.read(0x801u * 4u),
                                                              gpu_ro.read(0x800u * 4u),
                                                              gpu_ro.read(0x802u * 4u),
                                                              gpu_ro.read(0x804u * 4u),
                                                              gpu_ro.read(0x803u * 4u),
                                                              gpu_ro.read(0x806u * 4u),
                                                              gpu_ro.read(0x807u * 4u));
                                                        IOLog("yudi-gmu31: "
                                                              "cp-diag sqe "
                                                              "cntl=%08x "
                                                              "fault=%08x "
                                                              "base=%08x:%08x "
                                                              "bv_rptr=%08x\n",
                                                              gpu_ro.read(0x808u * 4u),
                                                              gpu_ro.read(0x821u * 4u),
                                                              gpu_ro.read(0x831u * 4u),
                                                              gpu_ro.read(0x830u * 4u),
                                                              gpu_ro.read(0xa98u * 4u));
                                                        gpu_ro.map->release();
                                                    } else {
                                                        IOLog("yudi-gmu31: "
                                                              "cp-diag gpu map "
                                                              "failed\n");
                                                    }
                                                    flushStep("cp-diag-done");
                                                }
                                                if (wanted == 8 &&
                                                    src_st == 0 &&
                                                    (gx_after & (1u << 31)) !=
                                                        0u) {
                                                    run_gpu_cp_smoke_test();
                                                }
                                                if (wanted == 9 &&
                                                    src_st == 0) {
                                                    run_gpu_zap_pas13();
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    if (cm3_ok == 0u || hfi_ok == 0u) prep_err = -5;
                }
                gmu.map->release();
            }
        }
    }

    YudiGmu31PrepareReadyFacts pfacts = {
        YUDI_GMU31_PREPARE_READY_VERSION,
        (uint32_t)sizeof(YudiGmu31PrepareReadyFacts),
        yudi_gmu31_ready_mask(),
        ok,
        ok,
        cm3_ok,
        hfi_ok,
        prep_err,
    };
    YudiGmu31PrepareReadyResult pres = {};
    int prc = yudi_gmu31_prepare_ready_submit(&pfacts, &pres);
    IOLog("yudi-gmu31: prepare-ready: prereq=0x%x fw=%u hfi_tbl=%u cm3=%u "
          "hfi_start=%u rc=%d fail=0x%02x report=%u\n",
          (unsigned)pfacts.prereq_mask, (unsigned)pfacts.firmware_verified,
          (unsigned)pfacts.hfi_tables_built, (unsigned)pfacts.cm3_released,
          (unsigned)pfacts.hfi_started, prc,
          (unsigned)pres.fail_mask, (unsigned)pres.report);
}
