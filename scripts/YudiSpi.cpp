// SPDX-License-Identifier: BSD-2-Clause-Patent
// Phase 2 of the touch port (C113): the Novatek controller hangs off GENI SPI SE13
// (/soc/spi@a94000, wrapper /soc/qcom,qupv3_1_geni_se@ac0000). The bring-up runs as
// three gated steps so each one is judged from the log alone:
//
//   yudi-spi=1  read-only snapshot: GCC branch state, the SE13 RCG, the four pins
//   yudi-spi=2  vote the QUPv3 clocks, mux gpio48-51 to qup13, read the GENI identity
//   yudi-spi=3  select the SE clock, program SPI, read the chip's bootloader id
//
// Addresses come from the stock vendor_boot base DTB, register offsets from Linux
// gcc-sm8450.c (QUPv3 branches, SE13 halt 0x28610, RCG 0x28618) and the pin encoding
// from pinctrl-sm8450.c (ctl = 0x1000*gpio, mux bit 2, pull bit 0, drive bit 6).
// The bus itself is UniXNU's QcomGeniSpi library; this file only supplies the MMIO
// callbacks, the clock/pin glue and the identification step.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "YudiLogConfig.h"

extern "C" {
#include "GeniSpi.h"
#include "YudiSmmuBypass.h"
#if defined(YUDI_SPI_WITH_NVT)
#include "NvtProtocol.h"
#endif
}
// scripts/YudiBootLog.cpp: the persistent window writer, used here to make each
// stage-1 read durable before the next one (C115).
extern "C" void yudi_log_flush_wait(const char *reason);
extern "C" int yudi_log_enabled(unsigned module, unsigned level);

namespace {
bool spiVerbose()
{
	return yudi_log_enabled(YUDI_LOG_SPI, 2) != 0;
}

bool spiTrace()
{
	return yudi_log_enabled(YUDI_LOG_SPI, 3) != 0;
}

// Stock base DTB: spi@a94000 reg 0xa94000+0x4000 (GIC SPI 358), wrapper
// qupv3_1_geni_se@ac0000 reg 0xac0000+0x2000, clock-controller@100000, pinctrl@f000000.
constexpr uint64_t seBase = 0x00990000;
constexpr uint64_t seSize = 0x4000;
constexpr uint64_t wrapperBase = 0x009c0000;
constexpr uint64_t wrapperSize = 0x2000;
constexpr uint64_t gccBase = 0x00100000;
// The vendor DTB's "pinctrl@f000000" is the block base; the per-GPIO registers start one
// 0x100000 tile later. liuqin_nvt.c (Xiaomi Pad 6 Pro, same SM8475) asserts
// tlmm-base 0xf000000 + gpio_offset 0x100000, nx769j (SM8650, cape-pinctrl) maps
// 0xf100000 directly, and the uke records note that reading 0xf000000 hits unbacked space
// and hangs the bus - which is exactly what killed the machine in C117.
constexpr uint64_t tlmmBase = 0x0f100000;
constexpr uint32_t gccGpll0Mode = 0x00000;    // GPLL0 L_VAL: bit 31 = lock
constexpr uint32_t gccVoteGpll0 = 0x62018;    // gcc_gpll0 enable_reg, bit 0
// The touch controller is on QUPv3_0 SE4 (spi@990000, wrapper @9c0000), not on the
// wrap1 SE13 this probe first aimed at: the stock dtbo puts novatek@0 behind ts_cs_active
// = gpio19/qup4 and the base DTB's qupv3_se4_spi_active is gpio16-19/qup4.
constexpr uint32_t gccVoteEnable = 0x62008;   // enable_reg of every QUPv3 branch
constexpr uint32_t gccHaltMahb = 0x27004;     // gcc_qupv3_wrap0_m_ahb_clk
constexpr uint32_t gccHaltSahb = 0x27008;     // gcc_qupv3_wrap0_s_ahb_clk
constexpr uint32_t gccHaltS5 = 0x274dc;       // gcc_qupv3_wrap0_s4_clk (SE4)
constexpr uint32_t gccRcgS5 = 0x274e4;        // gcc_qupv3_wrap0_s4_clk_src (cmd, cfg, m, n)
// Same SM8475 QUP0 offsets as liuqin/pong: M_AHB=6, S_AHB=7, CORE=8, CORE_2X=9.
constexpr uint32_t voteMahb = 1u << 6, voteSahb = 1u << 7, voteCore = 1u << 8,
                   voteCore2x = 1u << 9, voteS5 = 1u << 14;
constexpr uint32_t cbcrClkOff = 1u << 31;
constexpr uint32_t cbcrHwcg = 1u << 1;
// pinctrl-sm8450.c PINGROUP: gpio16-19 are muxed to qup4, and funcs[0] is gpio, so
// the qup4 function slot is 1. Drive 6 mA is the code the DT's drive-strength uses.
constexpr uint32_t tlmmStride = 0x1000;
constexpr unsigned tlmmFirstPin = 16, tlmmPins = 4, tlmmFuncQup4 = 1, tlmmDrive6mA = 2;
// The vendor node carries no reset line, only novatek,irq-gpio = <&tlmm 21 0x2001>, so the
// interrupt level is the cheapest proof of whether the die is running at all.
constexpr unsigned pinIrq = 21, tlmmWindowPins = 96;
// The touch node caps the bus at 9.6 MHz. The SE4 RCG supplies TCXO 19.2 MHz and
// GENI's oversampling=1 path uses a divider of 2 for 9.6 MHz.
constexpr uint32_t tcxoHz = 19200000, defaultHz = 9600000;
// The last stage this file implements: 9 is the firmware download, 10 the frames the
// running firmware announces. The boot arg is clamped so a typo cannot run past the code.
constexpr unsigned kMaxStage = 10;

struct Region {
	IOMemoryMap *keep;
	uintptr_t va;
};

bool mapRegion(uint64_t phys, uint64_t length, Region &region)
{
	IODeviceMemory *memory = IODeviceMemory::withRange(phys, length);
	if (!memory) {
		return false;
	}
	region.keep = memory->map(kIOMapAnywhere | kIOMapInhibitCache);
	memory->release();
	region.va = region.keep ? static_cast<uintptr_t>(region.keep->getVirtualAddress()) : 0;
	return region.va != 0;
}

uint32_t rd32(uintptr_t base, uint32_t reg)
{
	return *reinterpret_cast<volatile uint32_t *>(base + reg);
}

void wr32(uintptr_t base, uint32_t reg, uint32_t value)
{
	*reinterpret_cast<volatile uint32_t *>(base + reg) = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

uint32_t ioRd(void *ctx, uint32_t reg)
{
	return rd32(reinterpret_cast<uintptr_t>(ctx), reg);
}

void ioWr(void *ctx, uint32_t reg, uint32_t value)
{
	wr32(reinterpret_cast<uintptr_t>(ctx), reg, value);
}

void ioDelayUs(void *, unsigned us)
{
	IODelay(us);
}

bool bootArg(const char *name, unsigned *out)
{
	unsigned value = 0;
	if (!PE_parse_boot_argn(name, &value, sizeof value)) {
		return false;
	}
	*out = value;
	return true;
}

// RCG2 fields (Linux clk-rcg2.c): source select bits 10:8, pre-divisor bits 7:0,
// mode bits 13:12. A zero divisor means bypass; otherwise rate = parent*2/(div+1).
// gcc_parent_map_0 indexes TCXO 19.2 MHz (0), GPLL0 main (1) and GPLL0 even (6).
constexpr uint32_t rcgDfsrOffset = 0x14;
constexpr uint32_t rcgPerfCfgBase = 0x1c;
constexpr uint32_t rcgPerfMBase = 0x5c;
constexpr uint32_t rcgPerfNBase = 0x9c;
constexpr unsigned rcgPerfLevels = 8;
constexpr uint32_t rcgDfsEnable = 1u << 0;

uint64_t rcgRate(uint32_t cfg, uint32_t m, uint32_t n)
{
	static const uint64_t parent[8] = {tcxoHz, 600000000ull, 0, 0, 0, 0, 300000000ull, 0};
	uint64_t rate = parent[(cfg >> 8) & 7u];
	const uint32_t div = cfg & 0x1fu, mode = (cfg >> 12) & 3u;
	if (div) {
		rate = rate * 2 / (div + 1);
	}
	if (mode && n) {
		rate = rate * (m & 0xffffu) / (((~n) & 0xffffu) + (m & 0xffffu));
	}
	return rate;
}

// Same selection rule as Linux geni_se_clk_freq_match(): choose the source
// whose integer GENI divider gives the closest rate not above the request.
// An exact multiple ends the search. The returned level is the GENI_CLK_SEL
// value and the source rate is passed to geni_spi_set_clock().
bool dfsMatchClock(const uint64_t *rates, unsigned count, uint32_t requested,
		   unsigned *level, uint32_t *sourceHz)
{
	if (!rates || !count || !requested || !level || !sourceHz) {
		return false;
	}
	uint64_t bestDelta = ~0ull;
	for (unsigned i = 0; i < count; ++i) {
		if (!rates[i]) {
			continue;
		}
		const uint64_t divider = (rates[i] + requested - 1) / requested;
		const uint64_t actual = rates[i] / divider;
		const uint64_t delta = actual <= requested ? requested - actual : actual - requested;
		if (delta < bestDelta) {
			bestDelta = delta;
			*level = i;
			*sourceHz = static_cast<uint32_t>(rates[i]);
			if (!delta) {
				return true;
			}
		}
	}
	return bestDelta != ~0ull;
}

bool smmrMatches(uint32_t smr, uint16_t stream)
{
	if (!(smr & 0x80000000u)) {
		return false;
	}
	const uint32_t mask = (smr >> 16) & 0x7fffu;
	return (((smr ^ stream) & 0xffffu) & ~mask) == 0;
}

struct Board {
	// One mapping for the whole clock-controller@100000 block: every register below is
	// addressed from that base, so a single window keeps the offsets absolute.
	Region gcc, tlmm, wrapper, se, smmu;
	struct geni_spi spi;
	bool rcgDfs;
	unsigned rcgLevel;
	uint32_t rcgSourceHz;
};

// C180: SE DMA buffers are cached in CPU memory and made coherent explicitly.
// The DT says dma-coherent, but bypass SMMU traffic has not been proven to snoop
// on this port, so do not rely on that property.
constexpr size_t kDmaBytes = 64 * 1024;
struct DmaSession {
	IOBufferMemoryDescriptor *descriptor;
	uint8_t *virt;
	uint64_t phys;
};

void dmaCacheRange(void *p, size_t len, int op)
{
	uint64_t ctr;
	__asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
	const size_t line = 4u << ((ctr >> 16) & 15);
	uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~(line - 1);
	const uintptr_t end = reinterpret_cast<uintptr_t>(p) + len;
	for (; a < end; a += line) {
		if (op == 0) {
			__asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
		} else if (op == 1) {
			__asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
		} else {
			__asm__ volatile("dc ivac, %0" :: "r"(a) : "memory");
		}
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

void dmaClean(void *, void *p, size_t len) { dmaCacheRange(p, len, 0); }
void dmaCleanInval(void *, void *p, size_t len) { dmaCacheRange(p, len, 1); }
void dmaInval(void *, void *p, size_t len) { dmaCacheRange(p, len, 2); }

uint32_t smmuRead(void *ctx, uint32_t offset)
{
	return rd32(reinterpret_cast<uintptr_t>(ctx), offset);
}

bool prepareSpiDma(Board &board, DmaSession &dma)
{
	constexpr uint16_t qup0Sid = 0x5a3;
	constexpr uint64_t dmaLimit = 0x1000000000ull; // IDR2 reports the 36-bit input window
	const IOOptionBits options = static_cast<IOOptionBits>(kIODirectionInOut) |
		static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous) |
		static_cast<IOOptionBits>(kIOMemoryMapperNone);
	dma.descriptor = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
		kernel_task, options, 2 * kDmaBytes, (dmaLimit - 1) & ~uint64_t{4095});
	if (!dma.descriptor || dma.descriptor->prepare() != kIOReturnSuccess) {
		IOLog("yudi-dma: contiguous allocation/prepare failed\n");
		return false;
	}
	IOByteCount segment = 0;
	dma.phys = dma.descriptor->getPhysicalSegment(0, &segment, kIOMemoryMapperNone);
	dma.virt = static_cast<uint8_t *>(dma.descriptor->getBytesNoCopy());
	if (!dma.virt || !dma.phys || segment < 2 * kDmaBytes) {
		IOLog("yudi-dma: bad segment phys=%llx len=%llu virt=%p\n",
		      static_cast<unsigned long long>(dma.phys),
		      static_cast<unsigned long long>(segment), dma.virt);
		return false;
	}
	memset(dma.virt, 0, 2 * kDmaBytes);
	dmaCacheRange(dma.virt, 2 * kDmaBytes, 1);
	if (!mapRegion(0x15000000, 0xd0000, board.smmu)) {
		IOLog("yudi-dma: SMMU map failed\n");
		return false;
	}
	struct yudi_smmu_regs regs = {reinterpret_cast<void *>(board.smmu.va), smmuRead};
	const struct yudi_smmu_plan plan = yudi_plan_qup_bypass(&regs, qup0Sid, dma.phys, 2 * kDmaBytes);
	if (plan.error) {
		IOLog("yudi-dma: planner rejected: %s\n", plan.error);
		return false;
	}
	if (!plan.reuse) {
		// Publish S2CR before making the SMR valid. The selected slot was invalid
		// during planning; UFS slot112 and every other valid route are untouched.
		wr32(board.smmu.va, 0xc00 + 4 * plan.slot, plan.bank);
		if (rd32(board.smmu.va, 0xc00 + 4 * plan.slot) != plan.bank) {
			IOLog("yudi-dma: S2CR readback failed slot=%u\n", plan.slot);
			return false;
		}
		wr32(board.smmu.va, 0x800 + 4 * plan.slot, 0x80000000u | qup0Sid);
	}
	const uint32_t smr = rd32(board.smmu.va, 0x800 + 4 * plan.slot);
	const uint32_t s2cr = rd32(board.smmu.va, 0xc00 + 4 * plan.slot);
	if (smr != (0x80000000u | qup0Sid) || s2cr != plan.bank) {
		IOLog("yudi-dma: QUP route readback failed slot=%u smr=%08x s2cr=%08x\n",
		      plan.slot, smr, s2cr);
		return false;
	}
	board.spi.use_dma = 1;
	board.spi.dma.ctx = nullptr;
	board.spi.dma.clean = dmaClean;
	board.spi.dma.clean_inval = dmaCleanInval;
	board.spi.dma.inval = dmaInval;
	board.spi.dma.tx_virt = dma.virt;
	board.spi.dma.rx_virt = dma.virt + kDmaBytes;
	board.spi.dma.tx_phys = dma.phys;
	board.spi.dma.rx_phys = dma.phys + kDmaBytes;
	board.spi.dma.size = kDmaBytes;
	IOLog("yudi-dma: sid=%03x slot=%u bank=%u reuse=%d phys=%llx tx=%llx rx=%llx bytes=%zu\n",
	      qup0Sid, plan.slot, plan.bank, plan.reuse ? 1 : 0,
	      static_cast<unsigned long long>(dma.phys),
	      static_cast<unsigned long long>(board.spi.dma.tx_phys),
	      static_cast<unsigned long long>(board.spi.dma.rx_phys), kDmaBytes);
	yudi_log_flush_wait("dma-ready");
	return true;
}

// The probe reads registers whose power state the bootloader owns, and one of them
// resets the machine without reaching the panic path (C115). The log window is only
// flushed every 5 s, so each read is logged and flushed before the next one starts:
// whatever the last durable line says is the read that did not come back.
uint32_t readKeep(uintptr_t base, uint32_t reg, const char *label)
{
	const uint32_t value = rd32(base, reg);
	IOLog("yudi-spi: %s=%08x\n", label, value);
	yudi_log_flush_wait("spi");
	return value;
}

void snapshot(Board &b)
{
	const uint32_t gpll0 = readKeep(b.gcc.va, gccGpll0Mode, "gpll0");
	const uint32_t vote = readKeep(b.gcc.va, gccVoteEnable, "vote");
	const uint32_t mahb = readKeep(b.gcc.va, gccHaltMahb, "mahb");
	const uint32_t sahb = readKeep(b.gcc.va, gccHaltSahb, "sahb");
	const uint32_t se4 = readKeep(b.gcc.va, gccHaltS5, "se4");
	IOLog("yudi-spi: snap gpll0=%08x vote=%08x mahb=%08x sahb=%08x se4=%08x\n", gpll0, vote,
	      mahb, sahb, se4);
	yudi_log_flush_wait("spi");
	const uint32_t cmd = readKeep(b.gcc.va, gccRcgS5, "rcg-cmd");
	const uint32_t cfg = readKeep(b.gcc.va, gccRcgS5 + 4, "rcg-cfg");
	const uint32_t m = readKeep(b.gcc.va, gccRcgS5 + 8, "rcg-m");
	const uint32_t n = readKeep(b.gcc.va, gccRcgS5 + 12, "rcg-n");
	IOLog("yudi-spi: snap rcg cmd=%08x cfg=%08x m=%08x n=%08x sclk=%llu\n", cmd, cfg, m, n,
	      static_cast<unsigned long long>(rcgRate(cfg, m, n)));
	yudi_log_flush_wait("spi");
	// The TLMM window is opt-in: C117 shows the machine dies on the first pin access,
	// and nothing in the clock/GENI bring-up needs the pin values.
	unsigned pins = 0;
	if (!bootArg("yudi-spi-pins", &pins) || !pins) {
		return;
	}
	for (unsigned i = 0; i < tlmmPins; ++i) {
		const unsigned gpio = tlmmFirstPin + i;
		IOLog("yudi-spi: snap gpio%u ctl=%08x io=%08x\n", gpio,
		      rd32(b.tlmm.va, gpio * tlmmStride), rd32(b.tlmm.va, gpio * tlmmStride + 4));
		yudi_log_flush_wait("spi");
	}
}

void auditSmmu(Board &b)
{
	IOLog("yudi-smmu: enter (read-only global/stream audit)\n");
	yudi_log_flush_wait("smmu-enter");
	constexpr uint64_t smmuBase = 0x15000000;
	constexpr uint64_t smmuSize = 0xd0000;
	if (!mapRegion(smmuBase, smmuSize, b.smmu)) {
		IOLog("yudi-smmu: map failed (read-only audit skipped)\n");
		return;
	}
	const uint32_t scr0 = readKeep(b.smmu.va, 0x00, "smmu-scr0");
	const uint32_t idr0 = readKeep(b.smmu.va, 0x20, "smmu-idr0");
	const uint32_t idr1 = readKeep(b.smmu.va, 0x24, "smmu-idr1");
	const uint32_t idr2 = readKeep(b.smmu.va, 0x28, "smmu-idr2");
	const uint32_t gfsr = readKeep(b.smmu.va, 0x48, "smmu-gfsr");
	const uint32_t gfar = readKeep(b.smmu.va, 0x50, "smmu-gfar-lo");
	const uint32_t gfarHi = readKeep(b.smmu.va, 0x54, "smmu-gfar-hi");
	unsigned groups = idr0 & 0xffu, banks = idr1 & 0xffu;
	const unsigned pages = 1u << (((idr1 >> 28) & 7u) + 1);
	IOLog("yudi-smmu: scr0=%08x idr0=%08x idr1=%08x idr2=%08x groups=%u banks=%u pages=%u "
	      "gfsr=%08x gfar=%08x%08x\n", scr0, idr0, idr1, idr2, groups, banks, pages,
	      gfsr, gfarHi, gfar);
	yudi_log_flush_wait("smmu");
	if ((idr1 >> 31) || !groups || !banks || groups > 128 || banks > 128 ||
	    pages > 128 || (pages + banks) * 0x1000 > smmuSize) {
		IOLog("yudi-smmu: unsupported geometry, stop before SMR scan\n");
		return;
	}
	static const struct { const char *name; uint16_t sid; } streams[] = {
		{"qup0", 0x5a3}, {"gpi0", 0x5b6}, {"ufs", 0xe0},
	};
	for (const auto &stream : streams) {
		unsigned matches = 0;
		for (unsigned i = 0; i < groups; ++i) {
			const uint32_t smr = rd32(b.smmu.va, 0x800 + 4 * i);
			if (!smmrMatches(smr, stream.sid)) {
				continue;
			}
			const uint32_t s2cr = rd32(b.smmu.va, 0xc00 + 4 * i);
			const unsigned bank = s2cr & 0xffu;
			if (bank >= banks) {
				IOLog("yudi-smmu: %s sid=%03x slot=%u smr=%08x s2cr=%08x badbank\n",
				      stream.name, stream.sid, i, smr, s2cr);
				continue;
			}
			const uint32_t cbar = readKeep(b.smmu.va, 0x1000 + 4 * bank, "smmu-cbar");
			const uint32_t cba2r = readKeep(b.smmu.va, 0x1800 + 4 * bank, "smmu-cba2r");
			const uint32_t cb = (pages + bank) * 0x1000;
			const uint32_t sctlr = readKeep(b.smmu.va, cb + 0x00, "smmu-cb-sctlr");
			const uint32_t ttbr0Lo = readKeep(b.smmu.va, cb + 0x20, "smmu-cb-ttbr0-lo");
			const uint32_t ttbr0Hi = readKeep(b.smmu.va, cb + 0x24, "smmu-cb-ttbr0-hi");
			const uint32_t tcr = readKeep(b.smmu.va, cb + 0x30, "smmu-cb-tcr");
			const uint32_t fsr = readKeep(b.smmu.va, cb + 0x58, "smmu-cb-fsr");
			const uint32_t far = readKeep(b.smmu.va, cb + 0x60, "smmu-cb-far-lo");
			const uint32_t farHi = readKeep(b.smmu.va, cb + 0x64, "smmu-cb-far-hi");
			IOLog("yudi-smmu: %s sid=%03x slot=%u smr=%08x s2cr=%08x type=%u bank=%u "
			      "cbar=%08x ctype=%u vmid=%u cba2r=%08x sctlr=%08x ttbr0=%08x%08x "
			      "tcr=%08x fsr=%08x far=%08x%08x\n", stream.name, stream.sid, i,
			      smr, s2cr, (s2cr >> 16) & 3u, bank, cbar, (cbar >> 16) & 3u,
			      cbar & 0xffu, cba2r, sctlr, ttbr0Hi, ttbr0Lo, tcr, fsr, farHi, far);
			yudi_log_flush_wait("smmu-stream");
			++matches;
		}
		if (!matches) {
			IOLog("yudi-smmu: %s sid=%03x no matching valid SMR\n", stream.name, stream.sid);
		}
		yudi_log_flush_wait("smmu");
	}
}

bool selectSpiClock(Board &b, uint32_t requestedHz);

bool enableClocks(Board &b, uint32_t requestedHz)
{
	// GPLL0 feeds the branch: a shared vote (bit 0 of its enable register), then the
	// lock bit is polled before anything depends on it.
	wr32(b.gcc.va, gccVoteGpll0, rd32(b.gcc.va, gccVoteGpll0) | 1u);
	for (unsigned i = 0; i < 10000 && !(rd32(b.gcc.va, gccGpll0Mode) & (1u << 31)); ++i) {
		IODelay(10);
	}
	IOLog("yudi-spi: gpll0=%08x\n", rd32(b.gcc.va, gccGpll0Mode));
	wr32(b.gcc.va, gccVoteEnable,
	     rd32(b.gcc.va, gccVoteEnable) | voteCore | voteCore2x | voteMahb | voteSahb | voteS5);
	// Select the SE4 source before waiting for its branch. DFS tables are
	// read-only here; non-DFS configuration must complete before GENI access.
	if (!selectSpiClock(b, requestedHz)) {
		return false;
	}
	// A branch with hardware clock gating (bit 1) reads CLK_OFF while idle and wakes on
	// access; only the branches without that bit must show CLK_OFF clear.
	auto running = [](uint32_t cbcr) { return !(cbcr & cbcrClkOff) || (cbcr & cbcrHwcg); };
	bool ok = false;
	for (unsigned i = 0; i < 2000 && !ok; ++i) {
		ok = running(rd32(b.gcc.va, gccHaltMahb)) && running(rd32(b.gcc.va, gccHaltSahb)) &&
		     !(rd32(b.gcc.va, gccHaltS5) & cbcrClkOff);
		if (!ok) {
			IODelay(10);
		}
	}
	IOLog("yudi-spi: vote=%08x mahb=%08x sahb=%08x se4=%08x ok=%u\n",
	      rd32(b.gcc.va, gccVoteEnable), rd32(b.gcc.va, gccHaltMahb),
	      rd32(b.gcc.va, gccHaltSahb), rd32(b.gcc.va, gccHaltS5), ok ? 1 : 0);
	yudi_log_flush_wait("spi");
	return ok;
}

// Separate step on purpose: C117 killed the machine on the first TLMM access, so the pin
// mux only runs when the caller asks for it (yudi-spi-mux=1).
void muxPins(Board &b)
{
	// Read-modify-write only the mux, pull and drive fields; the input/output enable and
	// the interrupt fields belong to the interrupt path, not here.
	const uint32_t mask = (0xfu << 2) | (0x3u << 0) | (0x7u << 6);
	const uint32_t bits = (tlmmFuncQup4 << 2) | (tlmmDrive6mA << 6);
	for (unsigned i = 0; i < tlmmPins; ++i) {
		volatile uint32_t *ctl = reinterpret_cast<volatile uint32_t *>(b.tlmm.va + (tlmmFirstPin + i) * tlmmStride);
		*ctl = (*ctl & ~mask) | bits;
	}
	__asm__ volatile("dsb sy" ::: "memory");
	for (unsigned i = 0; i < tlmmPins; ++i) {
		const unsigned gpio = tlmmFirstPin + i;
		IOLog("yudi-spi: gpio%u ctl=%08x\n", gpio, rd32(b.tlmm.va, gpio * tlmmStride));
		yudi_log_flush_wait("spi");
	}
}

bool selectSpiClock(Board &b, uint32_t requestedHz)
{
	const uint32_t dfrsr = rd32(b.gcc.va, gccRcgS5 + rcgDfsrOffset);
	b.rcgDfs = (dfrsr & rcgDfsEnable) != 0;
	if (b.rcgDfs) {
		uint64_t rates[rcgPerfLevels];
		for (unsigned i = 0; i < rcgPerfLevels; ++i) {
			const uint32_t cfg = rd32(b.gcc.va, gccRcgS5 + rcgPerfCfgBase + 4 * i);
			const uint32_t m = rd32(b.gcc.va, gccRcgS5 + rcgPerfMBase + 4 * i);
			const uint32_t n = rd32(b.gcc.va, gccRcgS5 + rcgPerfNBase + 4 * i);
			rates[i] = rcgRate(cfg, m, n);
			IOLog("yudi-spi: dfs%u cfg=%08x m=%08x n=%08x rate=%llu\n", i, cfg, m, n,
			      static_cast<unsigned long long>(rates[i]));
		}
		const unsigned current = (dfrsr & (0xfu << 1)) >> 1;
		if (!dfsMatchClock(rates, rcgPerfLevels, requestedHz, &b.rcgLevel, &b.rcgSourceHz)) {
			IOLog("yudi-spi: DFS has no usable source for %u Hz\n", requestedHz);
			return false;
		}
		IOLog("yudi-spi: dfsr=%08x current=%u selected=%u source=%u requested=%u\n",
		      dfrsr, current, b.rcgLevel, b.rcgSourceHz, requestedHz);
		yudi_log_flush_wait("spi");
		return true;
	}

	// Without DFS the ordinary RCG fields are writable. Preserve HW_CLK_CTRL,
	// clear mode/source/divisor, select TCXO and use divisor 1 (19.2 MHz).
	const uint32_t cfg = rd32(b.gcc.va, gccRcgS5 + 4);
	wr32(b.gcc.va, gccRcgS5 + 8, 0);
	wr32(b.gcc.va, gccRcgS5 + 12, 0);
	const uint32_t next = (cfg & (1u << 20)) | 1u;
	wr32(b.gcc.va, gccRcgS5 + 4, next);
	uint32_t cmd = rd32(b.gcc.va, gccRcgS5);
	wr32(b.gcc.va, gccRcgS5, cmd | 1u);
	for (unsigned i = 0; i < 500; ++i) {
		cmd = rd32(b.gcc.va, gccRcgS5);
		if (!(cmd & 1u)) {
			break;
		}
		IODelay(10);
	}
	const uint32_t rcfg = rd32(b.gcc.va, gccRcgS5 + 4);
	b.rcgLevel = 0;
	b.rcgSourceHz = tcxoHz;
	IOLog("yudi-spi: rcg cmd=%08x cfg=%08x m=%08x n=%08x sclk=%llu\n", cmd, rcfg,
	      rd32(b.gcc.va, gccRcgS5 + 8), rd32(b.gcc.va, gccRcgS5 + 12),
	      static_cast<unsigned long long>(rcgRate(rcfg, 0, 0)));
	yudi_log_flush_wait("spi");
	return !(cmd & 1u) && rcfg == next;
}

// One line per transfer attempt: the engine's own view (error bits, command status, FIFO
// levels) is the only evidence when the bus does not answer.
void logTransfer(Board &b, const char *tag, int rc)
{
	IOLog("yudi-spi: %s rc=%d irq=%08x geni=%08x txfs=%08x rxfs=%08x snap=%d txrem=%u rxrem=%u\n",
	      tag, rc, b.spi.snap_irq, b.spi.snap_status, b.spi.snap_txfs, b.spi.snap_rxfs,
	      b.spi.snap_valid, b.spi.last_tx_in, b.spi.last_rx_in);
	yudi_log_flush_wait("spi");
}

// The SE's own configuration as the hardware sees it: whether a command is still active,
// what the lengths and clock divider hold, and what the engine thinks its modes are.
void dumpSe(Board &b, const char *tag)
{
	static const uint32_t regs[] = {
		0x20, 0x24, 0x28, 0x40, 0x48, 0x7c, 0x250, 0x25c, 0x268, 0x26c, 0x270,
		0x600, 0x610, 0x614, 0xe1c, 0x800, 0x804,
	};
	IOLog("yudi-spi: regs %s:", tag);
	for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i) {
		IOLog(" %03x=%08x", regs[i], rd32(b.se.va, regs[i]));
	}
	IOLog("\n");
	yudi_log_flush_wait("spi");
}

// The pins as plain GPIO: pong_goodix.c and liuqin_nvt.c both keep a bit-banged path for
// the same four lines, because the serial engine can be unusable on this hardware while the
// pads themselves are fine. Pin order in the DTB group is gpio48-51 = MISO, MOSI, CLK, CS.
constexpr unsigned pinMiso = 16, pinMosi = 17, pinClk = 18, pinCs = 19;
constexpr uint32_t pinCtlOutput = (2u << 6) | (1u << 9);   // 6 mA, output enabled
constexpr uint32_t pinCtlInput = (2u << 6);                // 6 mA, input

void pinCtl(Board &b, unsigned gpio, uint32_t value)
{
	wr32(b.tlmm.va, gpio * tlmmStride, value);
}

void pinOut(Board &b, unsigned gpio, bool high)
{
	wr32(b.tlmm.va, gpio * tlmmStride + 4, high ? 2u : 0u);
}

bool pinIn(Board &b, unsigned gpio)
{
	return (rd32(b.tlmm.va, gpio * tlmmStride + 4) & 1) != 0;
}

// C174: single-writer touch snapshot consumed by the HID layer. seq is odd while the writer
// updates the arrays and even after the release fence; readers retry unless before==after and
// even. Coordinates stay in firmware units (0.1 px, 28800x18000) until the HID transform.
volatile uint32_t native_touch_seq = 0, native_touch_count = 0;
volatile int native_touch_xs[NVT_POINT_SLOTS] = {}, native_touch_ys[NVT_POINT_SLOTS] = {};
volatile int native_touch_ids[NVT_POINT_SLOTS] = {};
struct nvt_fw_info touchFwInfo = {};

void nativeTouchPublish(const struct nvt_point *points, unsigned count)
{
	if (count > NVT_POINT_SLOTS) {
		count = NVT_POINT_SLOTS;
	}
	native_touch_seq = native_touch_seq + 1;
	__asm__ volatile("dmb ish" ::: "memory");
	native_touch_count = count;
	for (unsigned i = 0; i < count; ++i) {
		native_touch_ids[i] = points[i].id;
		native_touch_xs[i] = points[i].x;
		native_touch_ys[i] = points[i].y;
	}
	__asm__ volatile("dmb ish" ::: "memory");
	native_touch_seq = native_touch_seq + 1;
}

// C174: HID-side reader. Returns a consistent snapshot or false after a torn read; never
// exposes a mix of two frames. C linkage lets YudiTouch.cpp use it despite this file's
// anonymous namespace.
extern "C" bool yudi_touch_snapshot(uint32_t *seq, unsigned *count, int *xs, int *ys, int *ids,
                                    unsigned capacity)
{
	for (unsigned attempt = 0; attempt < 4; ++attempt) {
		const uint32_t before = native_touch_seq;
		if (before & 1u) {
			continue;
		}
		__asm__ volatile("dmb ish" ::: "memory");
		unsigned n = native_touch_count;
		if (n > capacity) {
			n = capacity;
		}
		for (unsigned i = 0; i < n; ++i) {
			ids[i] = native_touch_ids[i];
			xs[i] = native_touch_xs[i];
			ys[i] = native_touch_ys[i];
		}
		__asm__ volatile("dmb ish" ::: "memory");
		if (before == native_touch_seq) {
			*seq = before;
			*count = n;
			return true;
		}
	}
	return false;
}

// C173: stock's panel node resets the TDDI die through gpio0 with
// qcom,mdss-dsi-reset-sequence = <1 1 0 3 1 15> (high 1 ms, low 3 ms, high 15 ms) and the
// touch driver downloads its firmware right after the panel comes on. Our GOP path never
// touches gpio0, so the experiment replays that reset immediately before the download.
// The display will not come back (we do not re-run the DSI init), but the touch bus stays
// readable, which is all this test needs.
void panelReset(Board &b)
{
	pinCtl(b, 0, pinCtlOutput);
	pinOut(b, 0, true);
	IOSleep(1);
	pinOut(b, 0, false);
	IOSleep(3);
	pinOut(b, 0, true);
	IOSleep(15);
}

// The message ring only keeps the tail of a long boot (this board's userland logs a
// sandbox denial per property read), so the probe's verdict has to keep reappearing at
// the end of the ring or it is lost by the time the device is read.
struct SpiVerdict {
	volatile uint32_t irqCtl, irqLevel, count, stage, miso, cs, clk, mosi, edges;
	volatile int32_t rc[2];
	volatile uint32_t id[2][6];
	// Stage 10: the last THP frame the controller announced, so the beacon still carries
	// the touch verdict after the ring has wrapped. C153 adds the long-running observer's
	// poll count, the IRQ level it saw and the peak of the first full frames.
	volatile uint32_t frameCounter, frameType, frames, framePolls, frameIrqHigh, framePeak;
	// C164: the largest change the mutual-cap windows ever showed between two samples.
	volatile uint32_t frameMcap;
	// C168: how often the event/fw-info window (event_buf+0x50..0x9f) changed.
	volatile uint32_t frameEvt;
	// C169: recovery count and the last firmware-status value read back from event_buf+0x51.
	volatile uint32_t frameRecovery, frameFwStatus;
};

SpiVerdict verdict;

void spiBeacon(void *, wait_result_t)
{
	for (;;) {
		IOSleep(30000);
		IOLog("yudi-spi: beacon stage=%u irq21 ctl=%08x level=%u\n", verdict.stage,
		      verdict.irqCtl, verdict.irqLevel);
		if (verdict.edges) {
			IOLog("yudi-spi: beacon miso=%u cs=%u clk=%u mosi=%u edges=%u\n", verdict.miso,
			      verdict.cs, verdict.clk, verdict.mosi, verdict.edges);
		}
		for (unsigned i = 0; i < verdict.count && i < 2; ++i) {
			IOLog("yudi-spi: beacon %u rc=%d id=%02x%02x%02x%02x%02x%02x\n", i, verdict.rc[i],
			      verdict.id[i][0], verdict.id[i][1], verdict.id[i][2],
			      verdict.id[i][3], verdict.id[i][4], verdict.id[i][5]);
		}
		if (verdict.frames || verdict.framePolls) {
			IOLog("yudi-spi: beacon frames=%u counter=%u type=%u polls=%u irq-low=%u peak=%u mcap=%u evt=%u rec=%u st=%02x\n",
			      verdict.frames, verdict.frameCounter, verdict.frameType, verdict.framePolls,
			      verdict.frameIrqHigh, verdict.framePeak, verdict.frameMcap, verdict.frameEvt,
			      verdict.frameRecovery, verdict.frameFwStatus);
		}
		yudi_log_flush_wait("spi");
	}
}

// Which GPIO carries which SPI signal. The DTB only says the group is gpio48-51, so both
// orders are tried once: the vendor convention is MISO, MOSI, CLK, CS.
struct BitbangPins {
	unsigned miso, mosi, clk, cs;
};

BitbangPins bitbangPins = {pinMiso, pinMosi, pinClk, pinCs};

// Mode 0, MSB first. Writes spin instead of calling IODelay: the pad writes are already tens
// of nanoseconds apart and the chip is rated for 9.6 MHz. Reads did keep IODelay(1), which is
// rounded up by the platform to ~118 us: a 109-byte report read measured 210 ms (4 kbit/s),
// far too slow to catch a report that only lives one scan. Both directions now spin, with a
// short settle before the rising edge so MISO has time to change.
inline void bitSpin()
{
	for (unsigned i = 0; i < 12; ++i) {
		__asm__ volatile("nop");
	}
}

int bitbangXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
	Board *b = static_cast<Board *>(ctx);
	unsigned cs = bitbangPins.cs, clk = bitbangPins.clk, mosi = bitbangPins.mosi, miso = bitbangPins.miso;
	pinOut(*b, cs, false);
	if (!rx) {
		for (size_t i = 0; i < len; ++i) {
			const uint8_t out = tx ? tx[i] : 0xff;
			for (int bit = 7; bit >= 0; --bit) {
				pinOut(*b, mosi, ((out >> bit) & 1) != 0);
				__asm__ volatile("nop; nop; nop; nop; nop; nop");
				pinOut(*b, clk, true);
				__asm__ volatile("nop; nop; nop; nop; nop; nop");
				pinOut(*b, clk, false);
			}
		}
		IODelay(10);
		pinOut(*b, cs, true);
		return 0;
	}
	for (size_t i = 0; i < len; ++i) {
		const uint8_t out = tx ? tx[i] : 0xff;
		uint8_t in = 0;
		for (int bit = 7; bit >= 0; --bit) {
			pinOut(*b, mosi, ((out >> bit) & 1) != 0);
			bitSpin();
			pinOut(*b, clk, true);
			bitSpin();
			in = static_cast<uint8_t>((in << 1) | (pinIn(*b, miso) ? 1 : 0));
			pinOut(*b, clk, false);
		}
		if (rx) {
			rx[i] = in;
		}
	}
	IODelay(10);
	pinOut(*b, cs, true);
	return 0;
}

// The NT36532 frame (document97/UniXNU-liuqin and the sheng lineage agree): a three byte
// page select, 20 us for the part to latch it, then address low + one dummy byte before
// the data. The older 0x03 command belongs to a different family and reads back zeros.
int bitbangPageSelect(Board &b, uint32_t address)
{
	const uint8_t page[3] = {0xff, static_cast<uint8_t>(address >> 15),
	                         static_cast<uint8_t>(address >> 7)};
	if (bitbangXfer(&b, page, nullptr, sizeof page) != 0) {
		return -1;
	}
	IODelay(20);
	return 0;
}

int bitbangRead(Board &b, uint32_t address, uint8_t *out, size_t len)
{
	if (bitbangPageSelect(b, address) != 0) {
		return -1;
	}
	uint8_t tx[16], rx[16];
	if (len + 2 > sizeof tx) {
		return -1;
	}
	for (size_t i = 0; i < len + 2; ++i) {
		tx[i] = i == 0 ? static_cast<uint8_t>(address & 0x7f) : 0x00;
	}
	if (bitbangXfer(&b, tx, rx, len + 2) != 0) {
		return -1;
	}
	for (size_t i = 0; i < len; ++i) {
		out[i] = rx[i + 2];
	}
	return 0;
}

int bitbangWrite(Board &b, uint32_t address, const uint8_t *data, size_t len)
{
	if (bitbangPageSelect(b, address) != 0) {
		return -1;
	}
	uint8_t tx[16];
	if (len + 1 > sizeof tx) {
		return -1;
	}
	tx[0] = static_cast<uint8_t>(0x80 | (address & 0x7f));
	for (size_t i = 0; i < len; ++i) {
		tx[i + 1] = data[i];
	}
	return bitbangXfer(&b, tx, nullptr, len + 1);
}

void logId(const char *tag, const uint8_t *id, size_t len)
{
	IOLog("yudi-spi: bb %s id=%02x%02x%02x%02x%02x%02x raw=%02x%02x%02x%02x\n", tag,
	      id[0], id[1], id[2], id[3], id[4], id[5], id[0], id[1], id[2], id[3]);
	yudi_log_flush_wait("spi");
}

#if defined(YUDI_SPI_WITH_NVT)
int busXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
	Board *b = static_cast<Board *>(ctx);
	return geni_spi_transfer(&b->spi, tx, rx, len, 0);
}

void busDelay(void *, unsigned ms)
{
	IOSleep(ms);
}
#endif

// 7.3.5.9: the flashless part's download. The GENI engine never came up on this board, so
// the pads carry the whole protocol: nvt_* keeps the page select and the 7-bit offset
// framing, and bitbangXfer holds CS across one transfer, which is what it expects. The
// image is the vendor's novatek_nt36532_m80_fw_csot.bin, compiled in by build-yudi-spi.py
// so the probe never depends on a filesystem that does not exist yet.
#if defined(YUDI_SPI_WITH_NVT) && defined(YUDI_SPI_WITH_FW)
extern "C" const unsigned char yudi_nvt_fw[];
extern "C" const unsigned long yudi_nvt_fw_size;

int padXfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
	return bitbangXfer(ctx, tx, rx, len);
}

void padDelayMs(void *, unsigned ms)
{
	IOSleep(ms);
}

struct NvtIo {
	struct nvt_chip chip;
	struct nvt_bus bus;
	struct nvt_fw fw;
	void *scratch;
	void *rxbuf;
};

void nvtClose(NvtIo &io)
{
	if (io.scratch) {
		IOFree(io.scratch, NVT_TRANSFER_LEN + 8);
		io.scratch = nullptr;
	}
	if (io.rxbuf) {
		IOFree(io.rxbuf, NVT_READ_MAX + 2);
		io.rxbuf = nullptr;
	}
}

bool nvtOpen(Board &b, NvtIo &io)
{
	io.scratch = IOMalloc(NVT_TRANSFER_LEN + 8);
	io.rxbuf = IOMalloc(NVT_READ_MAX + 2);
	if (!io.scratch || !io.rxbuf) {
		IOLog("yudi-spi: dl no memory for the protocol buffers\n");
		nvtClose(io);
		return false;
	}
	memset(&io.chip, 0, sizeof io.chip);
	memset(&io.fw, 0, sizeof io.fw);
	io.bus.ctx = &b;
	io.bus.xfer = b.spi.use_dma ? busXfer : padXfer;
	io.bus.delay_ms = padDelayMs;
	io.chip.bus = &io.bus;
	io.chip.scratch = static_cast<uint8_t *>(io.scratch);
	io.chip.rxbuf = static_cast<uint8_t *>(io.rxbuf);
	io.chip.reset_retries = 10;   // the vendor's budget: 10 x 10 ms after boot_rdy
	return true;
}

void logCrc(NvtIo &io)
{
	struct nvt_chip &chip = io.chip;
	if (nvt_read_bld_crc(&chip, &io.fw)) {
		IOLog("yudi-spi: dl crc unreadable\n");
	} else {
		IOLog("yudi-spi: dl crc flags=%02x golden=%08x/%08x result=%08x/%08x host=%08x/%08x\n",
		      chip.crc_flags, chip.crc_golden[0], chip.crc_golden[1], chip.crc_result[0],
		      chip.crc_result[1], chip.crc_bin[0], chip.crc_bin[1]);
	}
	yudi_log_flush_wait("spi");
	// The vendor's NT36532_cascade_memory_map (.rodata) puts the status block at
	// 0x1FB536/0x1FB538/0x1FB514, not at the reference's 0x1FB533, so those three are read
	// next to the reference view.
	uint8_t status[2] = {0};
	if (nvt_read(&chip, 0x1fb536, status, 2) == 0) {
		IOLog("yudi-spi: dl bld 1fb536=%02x 1fb538=%02x\n", status[0], status[1]);
	}
	if (nvt_read(&chip, 0x1fb514, status, 2) == 0) {
		IOLog("yudi-spi: dl bld 1fb514=%02x%02x\n", status[0], status[1]);
	}
	yudi_log_flush_wait("spi");
}

// One write with its own line: the download is six minutes of pads at the measured clock,
// so every step that can fail on its own has to say so before the next one starts.
bool nvtWriteByte(NvtIo &io, const char *tag, uint32_t addr, uint8_t value)
{
	const int rc = nvt_write_byte(&io.chip, addr, value);
	IOLog("yudi-spi: dl %s %06x<-%02x rc=%d\n", tag, addr, value, rc);
	yudi_log_flush_wait("spi");
	return rc == 0;
}

void nvtWriteLe(NvtIo &io, const char *tag, uint32_t addr, uint32_t value, size_t len)
{
	const uint8_t bytes[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8),
	                          static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
	const int rc = nvt_write(&io.chip, addr, bytes, len);
	IOLog("yudi-spi: dl %s %06x<-%08x rc=%d\n", tag, addr, value, rc);
	yudi_log_flush_wait("spi");
}

void nvtLogRead(NvtIo &io, const char *tag, uint32_t addr, size_t len)
{
	uint8_t bytes[8] = {0};
	if (len > sizeof bytes) {
		len = sizeof bytes;
	}
	const int rc = nvt_read(&io.chip, addr, bytes, len);
	IOLog("yudi-spi: dl %s %06x rc=%d =%02x%02x%02x%02x\n", tag, addr, rc, bytes[0], bytes[1],
	      bytes[2], bytes[3]);
	yudi_log_flush_wait("spi");
}

// No read may follow a chunk: the vendor driver (nvt_update_firmware) leaves the bus alone
// between the last write and the boot handshake, and the runs that inserted a 16-byte
// read-back window after every chunk all stopped at reset state 0x9f while the one with no
// interleaved reads reached 0xa1. The chunk line therefore carries only the write result;
// the SRAM comparison moves to nvtVerify() after the firmware has booted.
//
// zeroDlm is the controlled experiment of C128.7: the DLM is filled with zeros and the golden
// becomes the CRC of zeros (0x169254b1), so a boot proves the bootloader's CRC engine sees the
// bytes this driver writes, and a repeat of 0x9f proves it reads a different region.
static uint8_t zeroBlock[4096];

bool nvtWritePartition(NvtIo &io, unsigned index, bool zeroDlm)
{
	const struct nvt_fw_partition &part = io.fw.part[index];
	const uint8_t *image = yudi_nvt_fw + part.bin_addr;
	uint32_t size = part.size + 1;
	if (static_cast<unsigned long>(part.bin_addr) + size > yudi_nvt_fw_size) {
		size = part.size;
	}
	uint32_t done = 0;
	unsigned chunk = 0;
	while (done < size) {
		uint32_t len = size - done;
		if (len > NVT_TRANSFER_LEN) {
			len = NVT_TRANSFER_LEN;
		}
		if (zeroDlm && len > sizeof zeroBlock) {
			len = sizeof zeroBlock;
		}
		if (len > sizeof zeroBlock) {
			len = sizeof zeroBlock;
		}
		const uint32_t addr = part.sram_addr + done;
		const int rc = nvt_write(&io.chip, addr, zeroDlm ? zeroBlock : image + done, len);
		IOLog("yudi-spi: dl %s chunk %u %06x len=%u rc=%d\n", part.name, chunk, addr, len, rc);
		yudi_log_flush_wait("spi");
		if (rc) {
			return false;
		}
		done += len;
		++chunk;
	}
	return true;
}

// The library's own download is one call; this repeats the sequence with a line per step and
// a read-back window per chunk, because the first run got reset state 0xa1 while the DLM CRC
// the bootloader computed (0x336aafaa) did not match the host's (0xe10f79bd).
void nvtDump(NvtIo &io, const char *tag, uint32_t addr, size_t len);

// C131: the boot verdict is written by the on-chip ROM, not by either image (the app cannot
// run before boot_ready), so the only remaining offline question is what the ROM is answering.
// This probe writes no firmware: it samples the state byte right after the bootloader reset,
// then exercises the second write encoding (offset byte without 0x80) on a register the image
// never touches, and puts the original value back.
void nvtProbeAfterReset(NvtIo &io)
{
	struct nvt_chip &chip = io.chip;
	const struct nvt_map *map = chip.map;
	uint8_t state[5] = {0};
	uint8_t previous = 0xee;
	for (unsigned i = 0; i < 15; ++i) {
		if (nvt_read(&chip, map->event_buf + 0x60, state, sizeof state) == 0 &&
		    state[0] != previous) {
			IOLog("yudi-spi: probe state=%02x%02x%02x%02x%02x poll=%u\n", state[0], state[1],
			      state[2], state[3], state[4], i);
			yudi_log_flush_wait("spi");
			previous = state[0];
		}
		IOSleep(20);
	}
	const uint32_t addr = 0x1fb536;
	uint8_t before[4] = {0};
	nvt_read(&chip, addr, before, 4);
	IOLog("yudi-spi: probe enc %06x before=%02x%02x%02x%02x\n", addr, before[0], before[1],
	      before[2], before[3]);
	yudi_log_flush_wait("spi");
	nvt_set_page(&chip, addr);
	uint8_t tx[5] = {static_cast<uint8_t>(addr & 0x7f), 0x5a, 0xa5, 0x3c, 0xc3};
	uint8_t rx[5] = {0};
	const int rc = chip.bus->xfer(chip.bus->ctx, tx, rx, sizeof tx);
	uint8_t after[4] = {0};
	nvt_read(&chip, addr, after, 4);
	IOLog("yudi-spi: probe enc rc=%d after=%02x%02x%02x%02x want=5aa53cc3\n", rc, after[0],
	      after[1], after[2], after[3]);
	yudi_log_flush_wait("spi");
	nvt_write(&chip, addr, before, sizeof before);
	uint8_t restored[4] = {0};
	nvt_read(&chip, addr, restored, 4);
	IOLog("yudi-spi: probe enc restore=%02x%02x%02x%02x\n", restored[0], restored[1],
	      restored[2], restored[3]);
	yudi_log_flush_wait("spi");
}

bool nvtDownload(NvtIo &io)
{
	struct nvt_chip &chip = io.chip;
	int rc = nvt_identify(&chip);
	IOLog("yudi-spi: dl identify rc=%d id=%02x%02x%02x%02x%02x%02x cascade=%d map=%s\n", rc,
	      chip.id[0], chip.id[1], chip.id[2], chip.id[3], chip.id[4], chip.id[5],
	      chip.cascade, chip.map ? chip.map->name : "-");
	yudi_log_flush_wait("spi");
	if (rc) {
		return false;
	}
	rc = nvt_fw_parse(&io.fw, yudi_nvt_fw, yudi_nvt_fw_size);
	if (rc) {
		IOLog("yudi-spi: dl image parse rc=%d size=%lu\n", rc, yudi_nvt_fw_size);
		yudi_log_flush_wait("spi");
		return false;
	}
	IOLog("yudi-spi: dl image parts=%u 2ndhdr=%d ILM %06x<-%06x/%u crc=%08x DLM %06x<-%06x/%u crc=%08x\n",
	      io.fw.count, io.fw.cascade_2nd_header, io.fw.part[0].sram_addr,
	      io.fw.part[0].bin_addr, io.fw.part[0].size, io.fw.part[0].crc,
	      io.fw.part[1].sram_addr, io.fw.part[1].bin_addr, io.fw.part[1].size,
	      io.fw.part[1].crc);
	yudi_log_flush_wait("spi");
	// C154: C128.1 booted the firmware with the library sequence (reset state 0xa1), while
	// the custom sequence below stalls at 0x9f with a DLM CRC mismatch. yudi-nvt-lib=1
	// selects the library again so the frame reader starts from a known-good boot.
	unsigned libArg = 0;
	if (bootArg("yudi-nvt-lib", &libArg) && libArg) {
		rc = nvt_download_firmware(&chip, &io.fw);
		IOLog("yudi-spi: dl lib rc=%d attempt=%u stage=%u wait=%02x reset=%02x%02x%02x%02x%02x\n",
		      rc, chip.dl_attempt, chip.dl_stage, chip.dl_wait_value, chip.dl_reset_state[0],
		      chip.dl_reset_state[1], chip.dl_reset_state[2], chip.dl_reset_state[3],
		      chip.dl_reset_state[4]);
		IOLog("yudi-spi: dl crc-reboot flag=%02x->%02x loop=%u tries=%u\n", chip.crc_flag_before,
		      chip.crc_flag_after, chip.crc_in_loop, chip.crc_clear_tries);
		yudi_log_flush_wait("spi");
		if (rc) {
			logCrc(io);
		} else {
			// C165: handoff 7.2. Read the bootloader CRC verdict back after a successful
			// download: result == golden means the ROM accepted both images in SRAM.
			const int crcRc = nvt_read_bld_crc(&chip, &io.fw);
			IOLog("yudi-spi: dl crc rd=%d flags=%02x ilm g=%08x r=%08x bin=%08x dlm g=%08x r=%08x bin=%08x\n",
			      crcRc, chip.crc_flags, chip.crc_golden[0], chip.crc_result[0],
			      chip.crc_bin[0], chip.crc_golden[1], chip.crc_result[1], chip.crc_bin[1]);
			yudi_log_flush_wait("spi");
		}
		return rc == 0;
	}
	const struct nvt_map *map = chip.map;
	unsigned zeroDlmArg = 0;
	const bool zeroDlm = bootArg("yudi-nvt-dlm-zero", &zeroDlmArg) && zeroDlmArg;
	if (zeroDlm) {
		io.fw.part[1].crc = 0x169254b1u;      // CRC over 82056 zero bytes, same algorithm
		IOLog("yudi-spi: dl experiment dlm-zero golden=169254b1\n");
		yudi_log_flush_wait("spi");
	}
	unsigned probeArg = 0;
	const bool probeSet = bootArg("yudi-nvt-probe", &probeArg);
	if (probeSet && probeArg == 2) {
		// C153: after a warm reset the controller is still running its firmware and the ROM
		// reset write no longer takes (the readback below returns 0). identify already chose
		// the memory map, so the frame reader can run without a download.
		IOLog("yudi-spi: dl skipped, reusing the running firmware\n");
		yudi_log_flush_wait("spi");
		return true;
	}
	nvtWriteByte(io, "reset", chip.swrst_sif, 0x69);
	// The reset is the one write the whole flashless handshake depends on; 0x69 must read back
	// or the chip never entered its bootloader and everything below talks to a dead bus.
	nvtLogRead(io, "reset", chip.swrst_sif, 1);
	IOSleep(5);
	if (probeSet && probeArg == 1) {
		nvtProbeAfterReset(io);
		return false;
	}
	nvtWriteLe(io, "ilm-des", map->ilm_des, io.fw.part[0].sram_addr, 3);
	nvtWriteLe(io, "ilm-len", map->ilm_length, io.fw.part[0].size, 3);
	nvtWriteLe(io, "ilm-crc", map->g_ilm_checksum, io.fw.part[0].crc, 4);
	nvtWriteLe(io, "dlm-des", map->dlm_des, io.fw.part[1].sram_addr, 3);
	nvtWriteLe(io, "dlm-len", map->dlm_length, io.fw.part[1].size, 3);
	nvtWriteLe(io, "dlm-crc", map->g_dlm_checksum, io.fw.part[1].crc, 4);
	// Read the descriptor block back before the bulk write: a lost 3-byte write here would
	// otherwise only surface as a CRC mismatch six minutes later.
	nvtLogRead(io, "ilm-des", map->ilm_des, 3);
	nvtLogRead(io, "ilm-len", map->ilm_length, 3);
	nvtLogRead(io, "ilm-crc", map->g_ilm_checksum, 4);
	nvtLogRead(io, "dlm-des", map->dlm_des, 3);
	nvtLogRead(io, "dlm-len", map->dlm_length, 3);
	nvtLogRead(io, "dlm-crc", map->g_dlm_checksum, 4);
	// NT36532_hw_info (.data:0x280) is 02 02: the probe copies byte0 to ts+0x3d8 and byte1 to
	// ts+0x3d9, so nvt_tx_auto_copy_mode() takes the mode-2 branch and writes 0x56 to
	// tx_auto_copy_en before the partitions, and nvt_wait_auto_copy() then polls that same
	// register through nvt_check_tx_auto_copy() until it reads 0. The DT carries no property
	// for either field, which is why runs 7-12 - written from the DT alone - did the direct
	// path and left the DLM in whatever the DMA had not copied.
	nvtWriteByte(io, "auto-copy", map->tx_auto_copy_en, 0x56);
	nvtLogRead(io, "auto-copy", map->tx_auto_copy_en, 1);
	const bool wrote = nvtWritePartition(io, 0, false) && nvtWritePartition(io, 1, zeroDlm);
	if (wrote) {
		// Mode 2 waits on tx_auto_copy_en, not on spi_dma_tx_info (that is the mode-1 register
		// the earlier runs polled). Every sample is logged: a value that never leaves 0x56 is a
		// different failure from one that clears after N milliseconds.
		uint8_t copy = 0xff;
		unsigned wait = 0;
		for (; wait < 200; ++wait) {
			if (nvt_read(&chip, map->tx_auto_copy_en, &copy, 1)) {
				break;
			}
			IOLog("yudi-spi: dl auto-copy poll=%u value=%02x\n", wait, copy);
			if (!copy) {
				break;
			}
			yudi_log_flush_wait("spi");
			IOSleep(10);
		}
		IOLog("yudi-spi: dl auto-copy done polls=%u value=%02x\n", wait, copy);
		yudi_log_flush_wait("spi");
	}
	if (!wrote) {
		logCrc(io);
		return false;
	}
	// No read of any kind between the last chunk and the handshake: the vendor driver leaves
	// the bus alone here (nvt_update_firmware), and every run that interleaved a read-back
	// stopped at 0x9f while the run without one reached 0xa1.
	uint8_t clear[7] = {0};
	rc = nvt_write(&chip, map->event_buf + 0x60, clear, sizeof clear);
	IOLog("yudi-spi: dl event-clear rc=%d\n", rc);
	yudi_log_flush_wait("spi");
	// 0x125850/0x125860 sit on page 0x25, which no other write touches; unless they land the
	// 0xAE never reaches the bootloader and the state byte below is stale SRAM, not a reply.
	uint8_t echo[7] = {0xee, 0xee, 0xee, 0xee, 0xee, 0xee, 0xee};
	if (nvt_read(&chip, map->event_buf + 0x60, echo, sizeof echo) == 0) {
		IOLog("yudi-spi: dl event-echo=%02x%02x%02x%02x%02x%02x%02x\n", echo[0], echo[1],
		      echo[2], echo[3], echo[4], echo[5], echo[6]);
		yudi_log_flush_wait("spi");
	}
	nvtWriteByte(io, "host-cmd", map->event_buf + 0x50, 0xae);
	nvtLogRead(io, "host-cmd", map->event_buf + 0x50, 1);
	nvtWriteByte(io, "boot-rdy", map->boot_rdy, 1);
	nvtLogRead(io, "boot-rdy", map->boot_rdy, 1);
	IOSleep(5);
	uint8_t state[5] = {0};
	unsigned polls = 0;
	uint8_t previous = 0xff;
	// The vendor's own budget for a 0xA0 request: 50 samples, 10 ms apart.
	for (; polls < 50; ++polls) {
		if (nvt_read(&chip, map->event_buf + 0x60, state, sizeof state)) {
			break;
		}
		if (state[0] != previous) {
			IOLog("yudi-spi: dl state %02x at poll=%u\n", state[0], polls);
			yudi_log_flush_wait("spi");
			previous = state[0];
		}
		if (state[0] >= 0xa0 && state[0] <= 0xaf) {
			break;
		}
		IOSleep(10);
	}
	const bool started = state[0] >= 0xa0 && state[0] <= 0xaf;
	IOLog("yudi-spi: dl %s polls=%u reset=%02x%02x%02x%02x%02x\n", started ? "ok" : "fail",
	      polls, state[0], state[1], state[2], state[3], state[4]);
	yudi_log_flush_wait("spi");
	logCrc(io);
	// The SRAM compare also runs after a failed boot: the bootloader's own DLM checksum
	// register (0x1FB504) reads a different value every run while the image is fixed, which
	// means the DLM region does not hold the image; the first bad offset says how far the
	// write got.
	if (!zeroDlm && nvt_verify_sram(&chip, &io.fw) == 0) {
		// Read back only after the firmware owns the chip: ILM is code and still has to match
		// the image, while DLM holds live variables and is expected to drift.
		IOLog("yudi-spi: sram ok=%u/%u/%u bad=%u/%u first=%d/%d crc=%08x/%08x host=%08x/%08x\n",
		      chip.sram_ok[0], chip.sram_ok[1], chip.sram_ok[2], chip.sram_bad[0],
		      chip.sram_bad[1], chip.sram_first_bad[0], chip.sram_first_bad[1],
		      chip.sram_crc[0], chip.sram_crc[1], io.fw.part[0].crc, io.fw.part[1].crc);
		yudi_log_flush_wait("spi");
	}
	// The compare above takes ~55 s; if 0x9f was only in-progress, the state has moved by now.
	uint8_t late[5] = {0};
	if (nvt_read(&chip, map->event_buf + 0x60, late, sizeof late) == 0) {
		IOLog("yudi-spi: dl late state=%02x%02x%02x%02x%02x\n", late[0], late[1], late[2],
		      late[3], late[4]);
		yudi_log_flush_wait("spi");
	}
	nvtDump(io, "event", map->event_buf, 32);
	return started || (late[0] >= 0xa0 && late[0] <= 0xaf);
}

// Raw window of the event buffer as hex lines: the frame header check can only say "invalid",
// this says what the chip actually left there.
void nvtDump(NvtIo &io, const char *tag, uint32_t addr, size_t len)
{
	uint8_t bytes[128];
	if (len > sizeof bytes) {
		len = sizeof bytes;
	}
	const int rc = nvt_read(&io.chip, addr, bytes, len);
	IOLog("yudi-spi: %s %06x rc=%d\n", tag, addr, rc);
	if (rc) {
		yudi_log_flush_wait("spi");
		return;
	}
	static const char digits[] = "0123456789abcdef";
	for (size_t off = 0; off < len; off += 32) {
		const size_t count = len - off < 32 ? len - off : 32;
		char line[2 * 32 + 1];
		for (size_t i = 0; i < count; ++i) {
			line[i * 2] = digits[bytes[off + i] >> 4];
			line[i * 2 + 1] = digits[bytes[off + i] & 0xf];
		}
		line[count * 2] = 0;
		IOLog("yudi-spi: %s +%u %s\n", tag, static_cast<unsigned>(off), line);
	}
	yudi_log_flush_wait("spi");
}

// 7.3.5.10: the firmware is running, so the event buffer now answers with THP frames. Read
// the info block, start scanning, and report the first frames: counter, type and the peak
// of the 40x60 matrix are enough to tell "no contact" from "the frame never arrives".
bool nvtFrames(Board &b, NvtIo &io)
{
	struct nvt_chip &chip = io.chip;
	const struct nvt_map *map = chip.map;
	IOSleep(300);
	nvtDump(io, "evt", map->event_buf, 128);
	nvtDump(io, "evt-peek", map->event_buf + NVT_THP_HEADER_LEN - 1, 32);
	// C169: liuqin/m81 evidence: the part reaches REK (0xa1) only after the host clears the
	// firmware status at event_buf+0x51; leaving 0xbb there (the old normal-mode write) drops it
	// into the ~18 s recovery loop that fills the report area with 0xfd.
	const int running = nvt_wait_running(&chip);
	struct nvt_fw_info info;
	int rc = nvt_get_fw_info(&chip, &info);
	IOLog("yudi-spi: fw info rc=%d run=%d state=%02x%02x%02x%02x%02x ver=%02x type=%02x grid=%ux%u abs=%ux%u pid=%04x defaulted=%d\n",
	      rc, running, chip.dl_reset_state[0], chip.dl_reset_state[1],
	      chip.dl_reset_state[2], chip.dl_reset_state[3], chip.dl_reset_state[4], info.fw_ver,
	      info.fw_type, info.x_num, info.y_num, info.abs_x_max, info.abs_y_max, info.pid,
	      info.defaulted);
	yudi_log_flush_wait("spi");
	touchFwInfo = info;
	const int cleared = nvt_clear_fw_status(&chip);
	IOLog("yudi-spi: fw status clear=%d status=%02x tries=%u\n", cleared, chip.fw_status,
	      chip.fw_status_tries);
	yudi_log_flush_wait("spi");
	// C172: the reference's start-scanning sequence (cmd 0x19 baseline update, doze delay,
	// cmd 0x01 mode 2). It used to time out before the part reached REK; now that it does,
	// the return code tells whether this firmware consumes host commands at all.
	const int started = nvt_start_scanning(&chip, &info);
	IOLog("yudi-spi: start-scan rc=%d\n", started);
	yudi_log_flush_wait("spi");
	nvtDump(io, "evt-after", map->event_buf, 128);
	uint8_t *frame = static_cast<uint8_t *>(IOMalloc(NVT_THP_FRAME_LEN));
	int16_t *matrix = static_cast<int16_t *>(IOMalloc(2400 * sizeof(int16_t)));
	if (!frame || !matrix) {
		IOLog("yudi-spi: frame buffers unavailable\n");
		if (frame) {
			IOFree(frame, NVT_THP_FRAME_LEN);
		}
		if (matrix) {
			IOFree(matrix, 2400 * sizeof(int16_t));
		}
		return false;
	}
	uint8_t header[NVT_THP_PEEK_LEN];
	unsigned valid = 0, frames = 0, last = ~0u;
	bool logged = false;
	for (unsigned i = 0; i < 3 && frames < 5; ++i) {
		const int peek = nvt_peek_frame_header(&chip, header);
		if (i < 3 || (peek == 0 && nvt_peek_valid(header))) {
			IOLog("yudi-spi: peek %u rc=%d hdr=%02x%02x%02x%02x%02x%02x%02x%02x valid=%d\n", i,
			      peek, header[0], header[1], header[2], header[3], header[4], header[5],
			      header[6], header[7], peek == 0 && nvt_peek_valid(header) ? 1 : 0);
			yudi_log_flush_wait("spi");
		}
		if (peek == 0 && nvt_peek_valid(header)) {
			++valid;
			const unsigned counter = nvt_peek_counter(header);
			verdict.frameCounter = counter;
			verdict.frameType = nvt_peek_type(header);
			if (counter != last) {
				last = counter;
				IOLog("yudi-spi: frame %u counter=%u type=%u\n", valid, counter,
				      verdict.frameType);
				yudi_log_flush_wait("spi");
			}
			if (!logged && nvt_read_frame(&chip, frame) == 0) {
				logged = true;
				nvt_frame_matrix(frame, matrix);
				int peak = 0;
				for (unsigned k = 0; k < 2400; ++k) {
					const int value = matrix[k] < 0 ? -matrix[k] : matrix[k];
					if (value > peak) {
						peak = value;
					}
				}
				IOLog("yudi-spi: frame full hdr=%d peak=%d m=%d,%d,%d,%d,%d,%d,%d,%d\n",
				      nvt_frame_header_valid(frame), peak, matrix[0], matrix[1],
				      matrix[2], matrix[3], matrix[4], matrix[5], matrix[6], matrix[7]);
				yudi_log_flush_wait("spi");
			}
			++frames;
		}
		IOSleep(50);
	}
	IOLog("yudi-spi: frames valid=%u irq21=%u\n", valid, pinIn(b, pinIrq) ? 1u : 0u);
	yudi_log_flush_wait("spi");
	IOFree(frame, NVT_THP_FRAME_LEN);
	IOFree(matrix, 2400 * sizeof(int16_t));
	return valid != 0;
}

// C153: the scan above runs inside the boot probe, long before the lock screen exists, so a
// touch can never line up with it. This observer reads the vendor's 109-byte touch report at
// 10 Hz for yudi-frames seconds (default 900) and prints every change; the heartbeat and the
// beacon keep the verdict after the message ring has wrapped. The caller hands over the
// NvtIo buffers, so this thread owns them and closes them on the way out.
constexpr unsigned defaultFrameSeconds = 900;

// C164: 0x125a00..0x126c00 holds 60x40 16-bit nodes, but the 109-byte report keeps its
// 0xFD fill even while the IRQ line is asserted, so the next question is whether that
// matrix is live scan data or a static table. Four 64-byte windows are re-read every 16
// polls (about 0.5 s) and compared byte by byte; a touch must move at least one of them.
// The vendor work_func neither writes an ack nor issues a host command after a report, so
// a changeless matrix means the analog front end never saw the finger.
// C172: the diff pipes change only for the first seconds after boot. Sample the scan engine's
// inputs as well: cascade RAW_PIPE0 (0x10B200) and BASELINE (0x109E00) plus the two diff pipes.
// Raw/baseline move every frame if the engine is scanning; diff can stay 0 without a touch.
constexpr uint32_t mcapWindow[4] = {0x10B200, 0x109E00, 0x128140, 0x11BFC4};
constexpr unsigned mcapWindowCount = 4, mcapWindowBytes = 64, mcapEveryPolls = 16;

// C159: the report is 109 bytes whose data byte 0 is the chip byte at event_buf: ten 6-byte
// slots {id<<3|event, xh, xl, yh, yl, pressure} and the checksum -sum(bytes 0..0x3f) at
// 0x40. nvt_read already carries the address phase and the dummy byte (the same alignment
// that makes the firmware info block parse as 60x40 / 28800x18000), so the slot indices are
// offset by zero, not one.
struct NvtReportSample {
	unsigned points, id, x, y, pressure;
	bool crcOk;
};

// C188: a later stall must be recoverable, but a failed download must not cause a tight
// download loop. Initial state is armed; after recovery only real points or three changing
// scan windows prove that the firmware is alive again.
struct NvtRecoveryState {
	unsigned stuckRun;
	unsigned esdRun;
	unsigned recoveries;
	unsigned flatRun;
	unsigned liveRun;
	bool armed;
};

extern "C" void nvtRecoveryInit(NvtRecoveryState &state)
{
	memset(&state, 0, sizeof state);
	state.armed = true;
}

extern "C" bool nvtRecoveryObserve(NvtRecoveryState &state, const uint8_t *report, unsigned points)
{
	bool esd = true, stuck = true;
	for (unsigned k = 0; k < 6; ++k) {
		esd = esd && report[k] == 0x77;
		stuck = stuck && (report[k] == 0xfd || report[k] == 0xfe);
	}
	state.stuckRun = stuck ? state.stuckRun + 1 : 0;
	state.esdRun = esd ? state.esdRun + 1 : 0;
	if (points) {
		state.armed = true;
		state.liveRun = 3;
		state.flatRun = 0;
	}
	if (state.armed && (state.stuckRun >= 10 || state.esdRun >= 10)) {
		++state.recoveries;
		state.armed = false;
		state.liveRun = 0;
		state.flatRun = 0;
		return true;
	}
	return false;
}

extern "C" bool nvtRecoveryScan(NvtRecoveryState &state, unsigned worstDelta)
{
	if (worstDelta) {
		state.flatRun = 0;
		if (!state.armed && ++state.liveRun >= 3) {
			state.armed = true;
		}
		return false;
	}
	++state.flatRun;
	if (state.armed && state.flatRun >= 6) {
		++state.recoveries;
		state.armed = false;
		state.liveRun = 0;
		state.flatRun = 0;
		return true;
	}
	return false;
}

extern "C" void nvtRecoveryResetRuns(NvtRecoveryState &state)
{
	state.stuckRun = 0;
	state.esdRun = 0;
	state.flatRun = 0;
	state.liveRun = 0;
}

void nvtRecoverFirmware(NvtIo &io, NvtRecoveryState &state, const char *reason, unsigned poll)
{
	nvt_chip &chip = io.chip;
	IOLog("yudi-spi: recovery reason=%s poll=%u attempt=%u\n", reason, poll,
	      state.recoveries);
	yudi_log_flush_wait("spi");
	const int recoveryRc = nvt_download_firmware(&chip, &io.fw);
	const int runningRc = recoveryRc == 0 ? nvt_wait_running(&chip) : -1;
	const int statusRc = runningRc == 0 ? nvt_clear_fw_status(&chip) : -1;
	IOLog("yudi-spi: recovery download rc=%d running=%d state=%02x status=%d fw=%02x tries=%u\n",
	      recoveryRc, runningRc, chip.dl_reset_state[0], statusRc,
	      chip.fw_status, chip.fw_status_tries);
	yudi_log_flush_wait("spi");
	nvtRecoveryResetRuns(state);
}

NvtReportSample nvtParseReport(const uint8_t *data)
{
	NvtReportSample sample = {0, 0, 0, 0, 0, false};
	unsigned sum = 0;
	for (unsigned k = 0; k < 0x40; ++k) {
		sum += data[k];
	}
	sample.crcOk = data[0x40] == static_cast<uint8_t>(-sum);
	for (unsigned s = 0; s < 10; ++s) {
		const uint8_t byte = data[6 * s];
		const unsigned id = (byte >> 3) - 1;
		const unsigned event = byte & 7u;
		if (event < 1 || event > 2 || id >= 10) {
			continue;
		}
		const unsigned x = (data[1 + 6 * s] << 8) | data[2 + 6 * s];
		const unsigned y = (data[3 + 6 * s] << 8) | data[4 + 6 * s];
		if (!sample.points) {
			sample.id = id;
			sample.x = x;
			sample.y = y;
			sample.pressure = data[5 + 6 * s] ? data[5 + 6 * s] : 1;
		}
		++sample.points;
	}
	return sample;
}

void nvtHexLog(const char *tag, const uint8_t *bytes, size_t len)
{
	static const char digits[] = "0123456789abcdef";
	for (size_t off = 0; off < len; off += 32) {
		const size_t count = len - off < 32 ? len - off : 32;
		char line[2 * 32 + 1];
		for (size_t i = 0; i < count; ++i) {
			line[2 * i] = digits[bytes[off + i] >> 4];
			line[2 * i + 1] = digits[bytes[off + i] & 0xf];
		}
		line[2 * count] = 0;
		IOLog("yudi-spi: %s +%u %s\n", tag, static_cast<unsigned>(off), line);
	}
}

// C163: the 109-byte legacy report is not at any single address the stock hw_info table
// names, so the neighbourhood is scanned page by page. A window only counts when the
// checksum validates and a second read returns the same bytes, which rules out the
// zero pages (their checksum trivially passes).
void nvtScanReport(struct nvt_chip &chip, uint32_t base)
{
	uint8_t first[109], second[109];
	if (nvt_read(&chip, base, first, sizeof first) != 0 ||
	    nvt_read(&chip, base, second, sizeof second) != 0) {
		return;
	}
	const NvtReportSample sample = nvtParseReport(first);
	const bool stable = memcmp(first, second, sizeof first) == 0;
	IOLog("yudi-spi: scan %08x crc=%u n=%u stable=%u b=%02x%02x%02x%02x\n", base,
	      sample.crcOk ? 1 : 0, sample.points, stable ? 1 : 0, first[0], first[1], first[2],
	      first[3]);
	if (sample.crcOk && stable) {
		nvtHexLog("scan", first, sizeof first);
		yudi_log_flush_wait("spi");
	}
}

void nvtFrameWatch(void *param, wait_result_t)
{
	NvtIo *owned = static_cast<NvtIo *>(param);
	NvtIo &io = *owned;
	struct nvt_chip &chip = io.chip;
	Board *board = static_cast<Board *>(io.bus.ctx);
	unsigned seconds = defaultFrameSeconds, mcapEnabled = 1, diagEnabled = 1;
	const bool verbose = spiVerbose();
	const bool trace = spiTrace();
	// C178: stock only calls nvt_clear_fw_status from raw/diff/baseline/selftest/fw-read
	// debug interfaces, never in probe/resume/point-report work. The liuqin-derived periodic
	// write is therefore opt-in for an A/B comparison; the one-time post-download clear and
	// the recovery path stay unchanged in this experiment.
	unsigned fwStatusClear = 0;
	bootArg("yudi-frames", &seconds);
	bootArg("yudi-mcap", &mcapEnabled);
	bootArg("yudi-fw-status", &fwStatusClear);
	// C170: one boot with yudi-diag=0 polls only the report, like liuqin/pipa, to tell whether the
	// extra page reads (mcap/live/evt/wide) are what pushes the firmware into its 0xfd state.
	bootArg("yudi-diag", &diagEnabled);
	const unsigned polls = seconds * 100;
	// C170: 65 bytes is the vendor point-report window (10 slots plus the checksum at 0x40);
	// liuqin and pipa both poll exactly this length.
	constexpr unsigned kReportLen = NVT_POINT_DATA_LEN;
	uint8_t report[kReportLen];
	uint8_t previous[kReportLen] = {0};
	uint8_t mcap[mcapWindowCount][mcapWindowBytes] = {};
	uint8_t mcapPrev[mcapWindowCount][mcapWindowBytes] = {};
	bool mcapHave = false, mcapSpike = false;
	// C168: event_buf+0x50..0x9f covers the host-command/status bytes and the whole fw info
	// block at +0x78. Offsets below 0x6d already ride in the 109-byte report read, but one
	// contiguous window keeps the whole block on the same 0.5 s time base.
	uint8_t evtPrev[0x50] = {};
	bool evtHave = false;
	unsigned evtSamples = 0, evtChanges = 0;
	// C165: handoff 7.3. Any byte that changes over time proves the firmware is executing.
	// C171: 0x125a00/0x126a00 were chosen under the wrong mcap premise and 0x122930 is the
	// single-map history; they are kept only as generic "does anything move" probes. No
	// conclusion may be drawn from these addresses being static.
	static const uint32_t liveAddr[] = {0x125860, 0x122930, 0x1229b0, 0x125900,
	                                    0x125a00, 0x126a00, 0x1fb50d};
	constexpr unsigned liveCount = sizeof liveAddr / sizeof liveAddr[0];
	uint8_t livePrev[liveCount][4] = {};
	bool liveValid[liveCount] = {};
	unsigned liveChanges[liveCount] = {};
	unsigned liveSamples = 0;
	// C166: wide byte-change sweep over 0x120000-0x128000. Any changing byte is a firmware heartbeat;
	// if nothing in 32 KB moves across many sweeps the firmware is not executing (H1).
	// C171: alternate between the cascade and single DIFF_PIPE regions; the comparison state is
	// reset on the switch so the two ranges never produce a false diff.
	constexpr uint32_t wideBases[2] = {0x109000, 0x128000};
	constexpr unsigned wideBytes = 0x3000, widePage = 4096, widePages = wideBytes / widePage;
	unsigned wideIndex = 0;
	uint32_t wideBase = wideBases[0];
	uint8_t *wideBuf = static_cast<uint8_t *>(IOMalloc(2 * wideBytes));
	uint8_t *widePrev = wideBuf, *wideCur = wideBuf ? wideBuf + wideBytes : nullptr;
	if (wideBuf) {
		memset(wideBuf, 0, 2 * wideBytes);
	}
	bool wideHave = false;
	unsigned wideSamples = 0, wideSpikeLogs = 0;
	unsigned mcapSamples = 0, mcapPeak = 0;
	unsigned changes = 0, irqLow = 0, bursts = 0;
	unsigned crcFailLogs = 0;
	NvtRecoveryState recovery;
	nvtRecoveryInit(recovery);
	// C160: the yudi DT puts the interrupt on tlmm 21 (novatek,irq-gpio = <&tlmm 21 0x2001>)
	// but the bootloader leaves that pad on function 3, so the IO register does not carry
	// the line. Select function 0 and keep the pull/drive fields it already has; the level
	// printed below is then the pad, not a peripheral's internal state.
	const uint32_t irqCtl = rd32(board->tlmm.va, pinIrq * tlmmStride);
	pinCtl(*board, pinIrq, irqCtl & ~3u);
	IOLog("yudi-spi: report irq21 ctl=%08x->%08x level=%u\n", irqCtl,
	      rd32(board->tlmm.va, pinIrq * tlmmStride), pinIn(*board, pinIrq) ? 1u : 0u);
	verdict.irqCtl = rd32(board->tlmm.va, pinIrq * tlmmStride);
	verdict.irqLevel = pinIn(*board, pinIrq) ? 1u : 0u;
	yudi_log_flush_wait("spi");
	// The firmware keeps its own log ring at the two addresses the stock hw_info table
	// carries; the stock driver dumps them whenever a report fails its checksum. Reading
	// them says whether the scanner ever ran, without touching anything.
	// The firmware keeps its own log ring at the addresses the memory map names; the cascade map
	// uses 0x121AFC/0x121B3C, the single map 0x122930/0x122970 (C171: read both pairs).
	static const uint32_t fwHistory[4] = {0x121AFC, 0x121B3C, 0x122930, 0x122970};
	IOLog("yudi-spi: report watch begin seconds=%u diag=%u fwstatus=%u\n", seconds, diagEnabled,
	      fwStatusClear);
	// C174: read-only panel lifecycle lines. gpio0 = panel reset, gpio20 = ESD IRQ,
	// gpio86 = TE (video mode may leave it unused). Never change their mux or direction.
	constexpr unsigned panelPins[3] = {0, 20, 86};
	for (unsigned gpio : panelPins) {
		IOLog("yudi-spi: panel gpio%u ctl=%08x io=%08x\n", gpio,
		      rd32(board->tlmm.va, gpio * tlmmStride),
		      rd32(board->tlmm.va, gpio * tlmmStride + 4));
	}
	yudi_log_flush_wait("spi");
	unsigned lastAsserted = 0;
	for (unsigned i = 0; i < polls; ++i) {
		const unsigned level = pinIn(*board, pinIrq) ? 1u : 0u;
		// C161/C171: the pad level is recorded but its polarity is still unknown (two boots
		// disagreed, TOUCH.md says rising). It never gates the report read; the counter below
		// only counts low samples, so read it as "time spent low", not as "asserted".
		const unsigned low = level ? 0u : 1u;
		if (low && !lastAsserted && verbose) {
			IOLog("yudi-spi: report irq21 low at poll=%u\n", i);
		}
		lastAsserted = low;
		irqLow += low;
		const int rc = nvt_read_points(&chip, report);
		const unsigned lowAfter = pinIn(*board, pinIrq) ? 0u : 1u;
		// C159: a pending report only lives until the next scan, so while the line is
		// asserted the same read is repeated quickly. The first sample that differs from
		// the slow one is the window the firmware filled for this touch.
		unsigned burstAt = ~0u;
		if (rc == 0 && low) {
			++bursts;
			if (bursts == 1 && verbose) {
				// First time the line is asserted: what the firmware itself recorded.
				uint8_t history[96];
				for (unsigned h = 0; h < 4; ++h) {
					if (nvt_read(&chip, fwHistory[h], history, sizeof history) == 0) {
						IOLog("yudi-spi: fw history %08x\n", fwHistory[h]);
						nvtHexLog("history", history, sizeof history);
						yudi_log_flush_wait("spi");
					}
				}
				// C163: the named addresses only held raw scan buffers, so sweep the pages
				// around the event buffer. A real report validates twice.
				for (uint32_t base = 0x125800; base < 0x126000; base += 0x80) {
					nvtScanReport(chip, base);
				}
				for (uint32_t base = 0x126800; base < 0x126c00; base += 0x80) {
					nvtScanReport(chip, base);
				}
				yudi_log_flush_wait("spi");
			}
			for (unsigned k = 0; k < 10; ++k) {
				uint8_t probe[kReportLen];
				IODelay(300);
				if (nvt_read_points(&chip, probe)) {
					break;
				}
				if (memcmp(probe, report, sizeof probe) == 0) {
					continue;
				}
				memcpy(report, probe, sizeof report);
				burstAt = k;
				break;
			}
		}
		// C169/C178: the liuqin-derived periodic status clear is optional on yudi. Independently,
		// pipa treats six 0x77 bytes as the ESD handshake and six 0xfd/0xfe bytes as a watchdog
		// reset. Report both states and re-download once when stuck persists.
		if (fwStatusClear && (i % 20) == 19) {
			(void)nvt_write_byte(&chip, chip.map->event_buf + NVT_EVENT_FW_STATUS, 0x00);
		}
		if (rc == 0) {
			if (recovery.stuckRun == 0 && report[0] == 0xfd) {
				IOLog("yudi-spi: report stuck fd at poll=%u\n", i);
				yudi_log_flush_wait("spi");
			}
			if (recovery.esdRun == 0 && report[0] == 0x77) {
				IOLog("yudi-spi: report esd 77 at poll=%u\n", i);
				yudi_log_flush_wait("spi");
			}
		}
		unsigned points = 0;
		if (rc == 0) {
			// C174: only a checksum-valid, non-recovery frame may update the snapshot. A bad
			// frame is dropped whole (never partially published); an empty valid frame is a
			// lift-all and is published as count=0 so HID can release previous contact IDs.
			const bool crcOk = nvt_points_checksum_ok(report) != 0;
			const int recoveryKind = nvt_points_recovery(report);
			struct nvt_point parsed[NVT_POINT_SLOTS];
			if (memcmp(report, previous, sizeof report) != 0) {
				memcpy(previous, report, sizeof report);
				++changes;
				if (crcOk && recoveryKind == 0) {
					points = nvt_parse_points(report, &touchFwInfo, parsed, NVT_POINT_SLOTS);
					nativeTouchPublish(parsed, points);
				}
				const unsigned firstX = points ? parsed[0].x : 0;
				const unsigned firstY = points ? parsed[0].y : 0;
				const unsigned firstId = points ? parsed[0].id : 0;
				const bool detailed = points || burstAt != ~0u;
				const bool reportLog = verbose ?
				    (detailed || changes <= 8 || (changes % 256) == 0) :
				    (changes <= 2 || (changes % 1024) == 0);
				if (reportLog || (!crcOk && crcFailLogs < 8)) {
					if (reportLog) {
						IOLog("yudi-spi: report %u n=%u crc=%u rec=%d b0=%02x b1=%02x id=%u x=%u y=%u p=%u burst=%d low=%u/%u seq=%u\n",
						      changes, points, crcOk ? 1 : 0, recoveryKind, report[0], report[1],
						      firstId, firstX, firstY, points ? parsed[0].pressure : 0,
						      burstAt == ~0u ? -1 : static_cast<int>(burstAt), low, lowAfter,
						      native_touch_seq);
						yudi_log_flush_wait("spi");
					}
					if (trace && (detailed || changes <= 3)) {
						nvtHexLog("report", report, sizeof report);
						yudi_log_flush_wait("spi");
					} else if (!crcOk && crcFailLogs < 8) {
						// CRC failures remain bounded evidence even at the quiet level.
						++crcFailLogs;
						nvtHexLog("crc-fail", report, sizeof report);
						yudi_log_flush_wait("spi");
					}
				}
			}
			verdict.frames = points;
			verdict.frameCounter = changes;
			verdict.frameType = kReportLen;
			verdict.framePeak = points ? parsed[0].x : 0;
			verdict.frameIrqHigh = irqLow;
			verdict.framePolls = i + 1;
			if (nvtRecoveryObserve(recovery, report, points)) {
				nvtRecoverFirmware(io, recovery,
				                    recovery.stuckRun >= 10 ? "watchdog" : "esd", i);
				mcapHave = false;
				verdict.frameRecovery = recovery.recoveries;
				verdict.frameFwStatus = chip.fw_status;
			}
		}
		// C164: byte deltas over the four windows. Endianness is irrelevant: the same
		// permutation applies to both samples, and a touch moves either byte of a node.
		if (verbose && diagEnabled && mcapEnabled && i % mcapEveryPolls == mcapEveryPolls - 1) {
			unsigned worst = 0, worstWin = 0, sum[mcapWindowCount] = {0};
			const bool hadMcap = mcapHave;
			bool mcapReadOk = true;
			for (unsigned w = 0; w < mcapWindowCount; ++w) {
				if (nvt_read(&chip, mcapWindow[w], mcap[w], mcapWindowBytes) != 0) {
					sum[w] = 0xffffffffu;
					mcapReadOk = false;
					continue;
				}
				for (unsigned k = 0; k < mcapWindowBytes; ++k) {
					sum[w] += mcap[w][k];
					if (mcapHave) {
						const unsigned now = mcap[w][k], was = mcapPrev[w][k];
						const unsigned delta = now > was ? now - was : was - now;
						if (delta > worst) {
							worst = delta;
							worstWin = w;
						}
					}
				}
				memcpy(mcapPrev[w], mcap[w], mcapWindowBytes);
			}
			mcapHave = true;
			++mcapSamples;
			if (worst > mcapPeak) {
				mcapPeak = worst;
			}
			verdict.frameMcap = mcapPeak;
			if (mcapSamples <= 8 || (mcapSamples % 60) == 0) {
				IOLog("yudi-spi: mcap s=%u d=%u win=%u sum=%u,%u,%u,%u peak=%u\n", mcapSamples,
				      worst, worstWin, sum[0], sum[1], sum[2], sum[3], mcapPeak);
			}
			// One transition into a large delta is worth the raw bytes; staying there would
			// add two hex lines per half second to an already busy ring.
			const bool spike = worst > 12;
			if (spike && !mcapSpike) {
				nvtHexLog("mcap", mcap[worstWin], mcapWindowBytes);
			}
			mcapSpike = spike;
			if (hadMcap && mcapReadOk && nvtRecoveryScan(recovery, worst)) {
				nvtRecoverFirmware(io, recovery, "scan-flat", i);
				mcapHave = false;
				verdict.frameRecovery = recovery.recoveries;
				verdict.frameFwStatus = chip.fw_status;
			} else {
				verdict.frameRecovery = recovery.recoveries;
			}
			if (mcapSamples <= 8 || (mcapSamples % 60) == 0) {
				yudi_log_flush_wait("spi");
			}
		}
		if (verbose && diagEnabled && i % mcapEveryPolls == mcapEveryPolls - 1) {
			// C165: 4-byte time series per candidate; log only the first three changes of each.
			for (unsigned a = 0; a < liveCount; ++a) {				uint8_t cur[4] = {0};
				if (nvt_read(&chip, liveAddr[a], cur, sizeof cur) != 0) {
					continue;
				}
				if (liveValid[a] && memcmp(cur, livePrev[a], sizeof cur) != 0) {
					if (++liveChanges[a] <= 3) {
						IOLog("yudi-spi: live %06x change=%u %02x%02x%02x%02x->%02x%02x%02x%02x s=%u\n",
						      liveAddr[a], liveChanges[a], livePrev[a][0], livePrev[a][1],
						      livePrev[a][2], livePrev[a][3], cur[0], cur[1], cur[2], cur[3],
						      liveSamples + 1);
					}
				}
				memcpy(livePrev[a], cur, sizeof cur);
				liveValid[a] = true;
			}
			++liveSamples;
			if (liveSamples % 120 == 0) {
				IOLog("yudi-spi: live s=%u changes=%u,%u,%u,%u,%u,%u,%u\n", liveSamples,
				      liveChanges[0], liveChanges[1], liveChanges[2], liveChanges[3],
				      liveChanges[4], liveChanges[5], liveChanges[6]);
			}
			yudi_log_flush_wait("spi");
		}
		// C168: 0.5 s time series of the event/status/fw-info block. The 109-byte report read
		// already samples +0x00..+0x6c every poll, so a change here is either a host-command
		// handshake or the firmware rewriting its own info block.
		if (verbose && diagEnabled && i % mcapEveryPolls == mcapEveryPolls - 1) {
			uint8_t evt[0x50];
			if (nvt_read(&chip, chip.map->event_buf + 0x50, evt, sizeof evt) == 0) {
				if (evtHave && memcmp(evt, evtPrev, sizeof evt) != 0 && ++evtChanges <= 3) {
					IOLog("yudi-spi: evt change=%u s=%u\n", evtChanges, evtSamples + 1);
					nvtHexLog("evt-old", evtPrev, sizeof evtPrev);
					nvtHexLog("evt-new", evt, sizeof evt);
					yudi_log_flush_wait("spi");
				}
				memcpy(evtPrev, evt, sizeof evt);
				evtHave = true;
				++evtSamples;
				verdict.frameEvt = evtChanges;
				if (evtSamples % 120 == 0) {
					IOLog("yudi-spi: evt s=%u changes=%u\n", evtSamples, evtChanges);
					yudi_log_flush_wait("spi");
				}
			}
		}
		if (verbose && diagEnabled && wideBuf && i % 500 == 499) {
			bool ok = true;
			for (unsigned off = 0; off < wideBytes; off += widePage) {
				if (nvt_read(&chip, wideBase + off, wideCur + off, widePage) != 0) {
					ok = false;
					break;
				}
			}
			if (ok) {
				unsigned diff = 0, first = ~0u, last = 0, pageDiff[widePages] = {0};
				if (wideHave) {
					for (unsigned k = 0; k < wideBytes; ++k) {
						if (wideCur[k] != widePrev[k]) {
							++diff;
							++pageDiff[k / widePage];
							if (first == ~0u) {
								first = k;
							}
							last = k;
						}
					}
				}
				++wideSamples;
				IOLog("yudi-spi: wide s=%u diff=%u first=%06x last=%06x pages=%u,%u,%u\n",
				      wideSamples, diff, first == ~0u ? 0u : wideBase + first, wideBase + last,
				      pageDiff[0], pageDiff[1], pageDiff[2]);
				if (diff && wideSpikeLogs < 6) {
					++wideSpikeLogs;
					const unsigned at = first & ~15u;
					IOLog("yudi-spi: wide first-change at %06x\n", wideBase + at);
					nvtHexLog("wide-old", widePrev + at, 32);
					nvtHexLog("wide-new", wideCur + at, 32);
				}
				uint8_t *swap = widePrev;
				widePrev = wideCur;
				wideCur = swap;
				wideHave = true;
				verdict.frameMcap = verdict.frameMcap | (diff ? 0x8000u : 0u);
				wideIndex ^= 1u;
				wideBase = wideBases[wideIndex];
				wideHave = false;
			} else {
				IOLog("yudi-spi: wide read failed\n");
			}
			yudi_log_flush_wait("spi");
		}
		if (i % 3000 == 2999) {
			IOLog("yudi-spi: report polls=%u changes=%u points=%u bursts=%u low=%u panel io0=%u io20=%u io86=%u\n",
			      i + 1, changes, points, bursts, low, pinIn(*board, 0) ? 1u : 0u,
			      pinIn(*board, 20) ? 1u : 0u, pinIn(*board, 86) ? 1u : 0u);
			yudi_log_flush_wait("spi");
		}
		IOSleep(10);
	}
	IOLog("yudi-spi: report end polls=%u changes=%u bursts=%u irq-low=%u\n", polls, changes,
	      bursts, irqLow);
	yudi_log_flush_wait("spi");
	if (wideBuf) {
		IOFree(wideBuf, 2 * wideBytes);
	}
	nvtClose(io);
	IOFree(owned, sizeof *owned);
}
#endif

}  // namespace

extern "C" void yudi_spi_probe(void)
{
	unsigned stage = 0;
	if (!bootArg("yudi-spi", &stage) || stage < 1) {
		return;
	}
	if (stage > kMaxStage) {
		stage = kMaxStage;
	}
	unsigned hz = defaultHz, mode = 0, ident = 1, dmaEnabled = 0;
	bootArg("yudi-spi-hz", &hz);
	bootArg("yudi-spi-mode", &mode);
	bootArg("yudi-spi-ident", &ident);
	bootArg("yudi-spi-dma", &dmaEnabled);
	if (hz < 100000 || hz > 50000000) {
		hz = defaultHz;
	}
	IOLog("yudi-spi: stage=%u hz=%u mode=%u ident=%u\n", stage, hz, mode, ident);
	yudi_log_flush_wait("spi-enter");

	static Board board;
	// clock-controller@100000's reg window is 0x1f0000 long; the probe only reaches the
	// GPLL0 vote (0x62018), the wrap1 branches and the SE13 RCG, so 0x70000 is enough.
	if (!mapRegion(gccBase, 0x70000, board.gcc)) {
		IOLog("yudi-spi: map failed gcc\n");
		return;
	}
	IOLog("yudi-spi: gcc mapped\n");
	yudi_log_flush_wait("spi");
	if (!mapRegion(tlmmBase, tlmmWindowPins * tlmmStride, board.tlmm)) {
		IOLog("yudi-spi: map failed tlmm\n");
		return;
	}
	IOLog("yudi-spi: tlmm mapped\n");
	yudi_log_flush_wait("spi");
	snapshot(board);
	// C176: keep the read-only SMMU/DFS investigation available without changing
	// the bus-access surface of a normal touch experiment. Set yudi-smmu=1 only
	// when that audit is the purpose of the boot.
	unsigned smmuAudit = 0;
	bootArg("yudi-smmu", &smmuAudit);
	if (smmuAudit) {
		auditSmmu(board);
	}
	if (stage < 2) {
		IOLog("yudi-spi: done stage=1\n");
		return;
	}
	if (!enableClocks(board, hz)) {
		IOLog("yudi-spi: clocks not running, stop before the engine\n");
		return;
	}
	if (!mapRegion(wrapperBase, wrapperSize, board.wrapper) ||
	    !mapRegion(seBase, seSize, board.se)) {
		IOLog("yudi-spi: map failed wrapper/se\n");
		return;
	}
	board.spi.se = {reinterpret_cast<void *>(board.se.va), ioRd, ioWr, ioDelayUs};
	board.spi.wrapper = {reinterpret_cast<void *>(board.wrapper.va), ioRd, ioWr, ioDelayUs};
	// wrapper+0 reads 0x240c0801 and writes had no effect in every recorded run;
	// it is not a block soft-reset register. Leave the bootloader's SPI firmware
	// intact and decide from the actual protocol/FIFO identity below.
	int rc = geni_spi_read_info(&board.spi);
	IOLog("yudi-spi: info rc=%d proto=%u if_disable=%08x fw=%08x hwparam=%08x qup=%08x depth=%u width=%u\n",
	      rc, board.spi.info.protocol, board.spi.info.if_disable, board.spi.info.fw_revision,
	      board.spi.info.hw_param0, board.spi.info.qup_hw_version,
	      board.spi.info.tx_fifo_depth, board.spi.info.fifo_width_bits);
	if (stage < 3 || rc) {
		IOLog("yudi-spi: done stage=%u\n", rc ? 2u : stage);
		return;
	}
	unsigned mux = 0;
	bootArg("yudi-spi-mux", &mux);
	if (mux) {
		muxPins(board);
	} else {
		// The bootloader muxed gpio48-51 for the touch controller when it loaded its
		// firmware, and the first TLMM access resets this machine (C117), so the
		// transfer runs on whatever pin state was handed over.
		IOLog("yudi-spi: pins left as handed over\n");
	}
	board.spi.poll_limit = 200000;   // ~0.2 s per direction before cancel/abort
	board.spi.poll_only = 2;         // keep the top-level IRQ enable: the status stays pollable
	static DmaSession dma;
	if (dmaEnabled && board.spi.info.fifo_disabled) {
		if (!prepareSpiDma(board, dma)) {
			IOLog("yudi-dma: unavailable; GENI init will retain its normal refusal\n");
		}
	} else {
		IOLog("yudi-dma: disabled by boot arg or FIFO is available (enabled=%u)\n", dmaEnabled);
	}
	rc = geni_spi_init(&board.spi);
	IOLog("yudi-spi: init rc=%d fifo_disabled=%d dma=%d\n", rc,
	      board.spi.info.fifo_disabled, board.spi.use_dma);
	if (rc && stage < 7) {
		IOLog("yudi-spi: done stage=3 (engine refused; no clock or command was sent)\n");
		return;
	}
	if (rc) {
		// Keep the existing pad protocol path, but never call the SPI library's
		// clock/transfer entry points with a partially initialized engine.
		IOLog("yudi-spi: GENI unavailable (rc=%d); continuing with pad access only\n", rc);
	} else {
		rc = geni_spi_set_clock(&board.spi, hz, board.rcgSourceHz, board.rcgLevel);
		IOLog("yudi-spi: clock rc=%d sel=%u source=%u\n", rc, board.rcgLevel,
		      board.rcgSourceHz);
		if (!rc) {
			rc = geni_spi_setup(&board.spi, mode, 0);
			IOLog("yudi-spi: setup rc=%d\n", rc);
		}
		yudi_log_flush_wait("spi");
	}
	dumpSe(board, "after-setup");
	if (!rc && stage < 4) {
		// Loopback is the decisive split: the engine feeds MISO from MOSI internally, so a
		// block that completes here proves the configuration and leaves the pads as the
		// only suspect when it does not.
		uint8_t loopTx[4] = {0x5a, 0xa5, 0x0f, 0xf0};
		uint8_t loopRx[4] = {0};
		const int loopSetup = geni_spi_setup(&board.spi, GENI_SPI_LOOP, 0);
		IOLog("yudi-spi: loop-setup rc=%d\n", loopSetup);
		yudi_log_flush_wait("spi");
		if (!loopSetup) {
			logTransfer(board, "loopback", geni_spi_transfer(&board.spi, loopTx, loopRx, sizeof loopTx, 0));
			IOLog("yudi-spi: loop rx=%02x%02x%02x%02x\n", loopRx[0], loopRx[1], loopRx[2], loopRx[3]);
			yudi_log_flush_wait("spi");
		}
		geni_spi_setup(&board.spi, mode, 0);
	}
	if (!rc) {
		// Direction probes before the protocol: a TX-only block that completes but an RX
		// block that does not (or vice versa) separates a wiring problem from a protocol
		// problem.
		uint8_t probeTx[4] = {0xff, 0xff, 0xff, 0xff};
		uint8_t probeRx[4] = {0};
		logTransfer(board, "txonly", geni_spi_transfer(&board.spi, probeTx, nullptr, sizeof probeTx, 0));
		logTransfer(board, "rxonly", geni_spi_transfer(&board.spi, nullptr, probeRx, sizeof probeRx, 0));
	}
#if defined(YUDI_SPI_WITH_NVT)
	if (!rc && stage < 4) {
		uint8_t *scratch = static_cast<uint8_t *>(IOMalloc(NVT_TRANSFER_LEN + 8));
		uint8_t *rxbuf = static_cast<uint8_t *>(IOMalloc(NVT_READ_MAX + 2));
		if (!scratch || !rxbuf) {
			IOLog("yudi-spi: no memory for the protocol buffers\n");
		} else {
			struct nvt_bus bus = {&board, busXfer, busDelay};
			struct nvt_chip chip;
			memset(&chip, 0, sizeof chip);
			chip.bus = &bus;
			chip.scratch = scratch;
			chip.rxbuf = rxbuf;
			uint8_t id[6] = {0};
			const int read = nvt_read(&chip, 0x1FB104, id, sizeof id);
			IOLog("yudi-spi: read rc=%d id=%02x%02x%02x%02x%02x%02x\n", read,
			      id[0], id[1], id[2], id[3], id[4], id[5]);
			yudi_log_flush_wait("spi");
			if (read) {
				logTransfer(board, "read-see", read);
			}
			if (ident) {
				const int found = nvt_identify(&chip);
				IOLog("yudi-spi: identify rc=%d id=%02x%02x%02x%02x%02x%02x map=%s cascade=%d\n",
				      found, chip.id[0], chip.id[1], chip.id[2], chip.id[3], chip.id[4],
				      chip.id[5], chip.map ? chip.map->name : "-", chip.cascade);
			}
			IOFree(scratch, NVT_TRANSFER_LEN + 8);
			IOFree(rxbuf, NVT_READ_MAX + 2);
		}
	}
#else
	if (!rc) {
		uint8_t tx[8] = {0}, rx[8] = {0};
		rc = geni_spi_transfer(&board.spi, tx, rx, sizeof tx, 0);
		IOLog("yudi-spi: xfer rc=%d rx=%02x%02x%02x%02x%02x%02x%02x%02x\n", rc,
		      rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7]);
	}
#endif
	dumpSe(board, "after-probe");
	if (stage >= 4 && !board.spi.use_dma) {
		// The same four pins by hand: this separates "the engine will not run" from "nothing
		// answers on the pads", and it is the fallback both reference drivers keep.
		pinCtl(board, pinMosi, pinCtlOutput);
		pinCtl(board, pinClk, pinCtlOutput);
		pinCtl(board, pinCs, pinCtlOutput);
		pinCtl(board, pinMiso, pinCtlInput);
		pinOut(board, pinCs, true);
		pinOut(board, pinClk, false);
		// Pull-up on the interrupt line: the Novatek drives it low when it has something to
		// say, and a line that never moves means the die is not running.
		pinCtl(board, pinIrq, (3u << 0) | pinCtlInput);
		IOLog("yudi-spi: bitbang ctl=%08x %08x %08x %08x miso=%u irq%d=%u\n",
		      rd32(board.tlmm.va, pinMiso * tlmmStride),
		      rd32(board.tlmm.va, pinMosi * tlmmStride),
		      rd32(board.tlmm.va, pinClk * tlmmStride),
		      rd32(board.tlmm.va, pinCs * tlmmStride),
		      pinIn(board, pinMiso) ? 1u : 0u, pinIrq, pinIn(board, pinIrq) ? 1u : 0u);
		yudi_log_flush_wait("spi");
		verdict.stage = stage;
		verdict.irqCtl = rd32(board.tlmm.va, pinIrq * tlmmStride);
		verdict.irqLevel = pinIn(board, pinIrq) ? 1u : 0u;
		IOLog("yudi-spi: gpio%u ctl=%08x irq%d ctl=%08x level=%u\n", pinMiso,
		      rd32(board.tlmm.va, pinMiso * tlmmStride), pinIrq,
		      verdict.irqCtl, verdict.irqLevel);
		yudi_log_flush_wait("spi");
		{
			static const BitbangPins orders[2] = {{16, 17, 18, 19}, {19, 18, 17, 16}};
			static const char *const names[2] = {"mis48", "mis51"};
			uint8_t id[6];
			for (unsigned attempt = 0; attempt < 2; ++attempt) {
				bitbangPins = orders[attempt];
				// The flashless part sits in its boot loader until the host escapes it.
				uint8_t escape = 0xa5;
				bitbangXfer(&board, &escape, nullptr, 1);
				IODelay(200);
				memset(id, 0, sizeof id);
				const int rc = bitbangRead(board, 0x1fb104, id, sizeof id);
				IOLog("yudi-spi: bb %s esc-a5 rc=%d\n", names[attempt], rc);
				logId(names[attempt], id, sizeof id);
				verdict.rc[attempt] = rc;
				for (unsigned i = 0; i < sizeof id; ++i) {
					verdict.id[attempt][i] = id[i];
				}
				verdict.count = attempt + 1;
				const bool found = (id[0] | id[1] | id[2] | id[3] | id[4] | id[5]) != 0 &&
				                   (id[0] & id[1] & id[2] & id[3] & id[4] & id[5]) != 0xff;
				if (found) {
					break;
				}
			}
			verdict.irqLevel = pinIn(board, pinIrq) ? 1u : 0u;
			IOLog("yudi-spi: irq%d after=%u\n", pinIrq, verdict.irqLevel);
			yudi_log_flush_wait("spi");
			thread_t beacon = THREAD_NULL;
			if (kernel_thread_start(spiBeacon, nullptr, &beacon) == KERN_SUCCESS) {
				thread_deallocate(beacon);
			}
		}
	}
	// 7.3.5.3: the chip answers on some pin, but the DTB only names the group gpio48-51.
	// Instead of permuting roles blindly, drive three of them and watch the fourth: the pin
	// that moves while the others are being driven is the one the touch controller drives.
	if (stage >= 5 && !board.spi.use_dma) {
		static const unsigned pins[4] = {16, 17, 18, 19};
		// Pull-down inputs first, so a floating line reads 0 and a driven one is visible.
		for (unsigned i = 0; i < 4; ++i) {
			pinCtl(board, pins[i], 1u | pinCtlInput);
		}
		IOLog("yudi-spi: stage5 irq21=%u\n", pinIn(board, pinIrq) ? 1u : 0u);
		yudi_log_flush_wait("spi");

		unsigned foundMiso = 0, foundCs = 0, foundClk = 0, foundMosi = 0, edges = 0;
		for (unsigned a = 0; a < 4 && !foundMiso; ++a) {
			for (unsigned b = 0; b < 4 && !foundMiso; ++b) {
				if (b == a) {
					continue;
				}
				for (unsigned c = 0; c < 4 && !foundMiso; ++c) {
					if (c == a || c == b) {
						continue;
					}
					const unsigned d = 6 - a - b - c;
					const unsigned cs = pins[a], clk = pins[b], mosi = pins[c], miso = pins[d];
					pinCtl(board, cs, pinCtlOutput);
					pinCtl(board, clk, pinCtlOutput);
					pinCtl(board, mosi, pinCtlOutput);
					pinCtl(board, miso, 1u | pinCtlInput);
					pinOut(board, cs, false);
					unsigned transitions = 0, last = pinIn(board, miso) ? 1u : 0u;
					for (unsigned bit = 0; bit < 16; ++bit) {
						pinOut(board, mosi, ((0xa5u >> (bit & 7)) & 1) != 0);
						pinOut(board, clk, false);
						IODelay(1);
						unsigned sample = pinIn(board, miso) ? 1u : 0u;
						if (sample != last) {
							++transitions;
							last = sample;
						}
						pinOut(board, clk, true);
						IODelay(1);
						sample = pinIn(board, miso) ? 1u : 0u;
						if (sample != last) {
							++transitions;
							last = sample;
						}
					}
					pinOut(board, cs, true);
					if (transitions) {
						verdict.miso = miso;
						verdict.cs = cs;
						verdict.clk = clk;
						verdict.mosi = mosi;
						verdict.edges = transitions;
						foundMiso = miso;
						foundCs = cs;
						foundClk = clk;
						foundMosi = mosi;
						edges = transitions;
					}
					pinCtl(board, cs, 1u | pinCtlInput);
					pinCtl(board, clk, 1u | pinCtlInput);
					pinCtl(board, mosi, 1u | pinCtlInput);
					pinCtl(board, miso, 1u | pinCtlInput);
				}
			}
		}
		if (foundMiso) {
			IOLog("yudi-spi: stage5 miso=%u cs=%u clk=%u mosi=%u edges=%u\n", foundMiso,
			      foundCs, foundClk, foundMosi, edges);
			yudi_log_flush_wait("spi");
			bitbangPins = {foundMiso, foundMosi, foundClk, foundCs};
			pinCtl(board, foundMiso, pinCtlInput);
			pinCtl(board, foundMosi, pinCtlOutput);
			pinCtl(board, foundClk, pinCtlOutput);
			pinCtl(board, foundCs, pinCtlOutput);
			uint8_t id5[6] = {0, 0, 0, 0, 0, 0};
			uint8_t escape = 0xa5;
			bitbangXfer(&board, &escape, nullptr, 1);
			IODelay(200);
			const int rc5 = bitbangRead(board, 0x1fb104, id5, sizeof id5);
			IOLog("yudi-spi: stage5 rc=%d id=%02x%02x%02x%02x%02x%02x irq21=%u\n", rc5, id5[0],
			      id5[1], id5[2], id5[3], id5[4], id5[5], pinIn(board, pinIrq) ? 1u : 0u);
			verdict.rc[0] = rc5;
			for (unsigned i = 0; i < sizeof id5; ++i) {
				verdict.id[0][i] = id5[i];
			}
			verdict.count = 1;
		} else {
			IOLog("yudi-spi: stage5 no pin moved while the others were driven\n");
		}
		yudi_log_flush_wait("spi");
	}
	// 7.3.5.5: the frame above is the one both independent NT36532 implementations use;
	// a zero answer here is the boot loader's idle state, which the vendor driver releases
	// with 0x69 written to the reset register before reading again.
	if (stage >= 6 && !board.spi.use_dma) {
		static const BitbangPins order = {16, 17, 18, 19};
		bitbangPins = order;
		pinCtl(board, pinMiso, pinCtlInput);
		pinCtl(board, pinMosi, pinCtlOutput);
		pinCtl(board, pinClk, pinCtlOutput);
		pinCtl(board, pinCs, pinCtlOutput);
		uint8_t id6[6] = {0, 0, 0, 0, 0, 0};
		int rc6 = bitbangRead(board, 0x1fb104, id6, sizeof id6);
		IOLog("yudi-spi: stage6 read rc=%d id=%02x%02x%02x%02x%02x%02x\n", rc6, id6[0], id6[1],
		      id6[2], id6[3], id6[4], id6[5]);
		yudi_log_flush_wait("spi");
		if (id6[0] == 0 && id6[1] == 0 && id6[2] == 0 && id6[3] == 0 && id6[4] == 0 &&
		    id6[5] == 0) {
			const uint8_t reset = 0x69;
			const int wrc = bitbangWrite(board, 0x1fb43e, &reset, 1);
			IOSleep(5);
			uint8_t after[6] = {0, 0, 0, 0, 0, 0};
			rc6 = bitbangRead(board, 0x1fb104, after, sizeof after);
			IOLog("yudi-spi: stage6 swrst=%d read rc=%d id=%02x%02x%02x%02x%02x%02x\n", wrc, rc6,
			      after[0], after[1], after[2], after[3], after[4], after[5]);
			for (unsigned i = 0; i < sizeof after; ++i) {
				id6[i] = after[i];
			}
		}
		const bool trimOk = id6[3] == 0x32 && id6[4] == 0x65 && id6[5] == 0x03;
		IOLog("yudi-spi: stage6 trim=%s irq21=%u\n", trimOk ? "ok" : "mismatch",
		      pinIn(board, pinIrq) ? 1u : 0u);
		verdict.rc[0] = rc6;
		for (unsigned i = 0; i < sizeof id6; ++i) {
			verdict.id[0][i] = id6[i];
		}
		verdict.count = 1;
		verdict.stage = stage;
		yudi_log_flush_wait("spi");
	}
	if (stage >= 8 && !board.spi.use_dma) {
		// Protocol walk on the pads that just answered: sweep the bootloader's register
		// window so the addresses it accepts (and how stable they are) are known before any
		// firmware write is attempted. 0x1FB104 is the id the trim check reads; the
		// neighbours expose the status/CRC registers of the NT36532 bootloader map.
		static const uint32_t probes[] = {0x1fb104, 0x1fb100, 0x1fb0f0, 0x1fb0e0,
		                                  0x1fb120, 0x1fb130, 0x1fb200, 0x1fb43e};
		for (unsigned i = 0; i < sizeof probes / sizeof probes[0]; ++i) {
			uint8_t v[6] = {0};
			const int r = bitbangRead(board, probes[i], v, sizeof v);
			IOLog("yudi-spi: reg %06x rc=%d = %02x%02x%02x%02x%02x%02x\n", probes[i], r,
			      v[0], v[1], v[2], v[3], v[4], v[5]);
			yudi_log_flush_wait("spi");
		}
	}
	if (stage >= 9) {
		if (!board.spi.use_dma) {
			// Bit-banged fallback only: DMA mode owns the pins through the GENI engine.
			static const BitbangPins order = {16, 17, 18, 19};
			bitbangPins = order;
			pinCtl(board, pinMiso, pinCtlInput);
			pinCtl(board, pinMosi, pinCtlOutput);
			pinCtl(board, pinClk, pinCtlOutput);
			pinCtl(board, pinCs, pinCtlOutput);
		}
#if defined(YUDI_SPI_WITH_NVT) && defined(YUDI_SPI_WITH_FW)
		NvtIo io;
		if (nvtOpen(board, io)) {
			// C173: replay stock's panel/TDDI reset before the download so the firmware starts
			// in the same window stock gives it. The screen goes blank on purpose.
			unsigned panelResetArg = 0;
			if (bootArg("yudi-prst", &panelResetArg) && panelResetArg) {
				IOLog("yudi-spi: panel reset gpio0 (1/3/15 ms) before download\n");
				yudi_log_flush_wait("spi");
				panelReset(board);
			}
			const bool downloaded = nvtDownload(io);
			if (downloaded && stage >= 10) {
				verdict.frames = nvtFrames(board, io) ? 1u : 0u;
				// C153: the boot scan above is the only window the probe had; hand the
				// protocol buffers to an observer so a touch after the lock screen still
				// lands in the log. The stack copy below goes out of scope, so the thread
				// gets a heap copy whose bus pointer addresses its own copy.
				NvtIo *watch = static_cast<NvtIo *>(IOMalloc(sizeof *watch));
				if (watch) {
					*watch = io;
					watch->chip.bus = &watch->bus;
					watch->bus.ctx = &board;
					io.scratch = nullptr;
					io.rxbuf = nullptr;
					thread_t observer = THREAD_NULL;
					if (kernel_thread_start(nvtFrameWatch, watch, &observer) == KERN_SUCCESS) {
						thread_deallocate(observer);
					} else {
						IOLog("yudi-spi: watch thread not started\n");
						nvtClose(*watch);
						IOFree(watch, sizeof *watch);
					}
				}
			}
			nvtClose(io);
		}
#else
		IOLog("yudi-spi: stage 9 needs the embedded image and the pinned protocol\n");
		yudi_log_flush_wait("spi");
#endif
	}
	IOLog("yudi-spi: done stage=%u\n", stage);
}
