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
#include <pexpert/pexpert.h>
#include <string.h>

extern "C" {
#include "GeniSpi.h"
#if defined(YUDI_SPI_WITH_NVT)
#include "NvtProtocol.h"
#endif
}
// scripts/YudiBootLog.cpp: the persistent window writer, used here to make each
// stage-1 read durable before the next one (C115).
extern "C" void yudi_log_flush_wait(const char *reason);

namespace {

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
constexpr uint32_t qupSwReset = 0x0;   // QUPv3 wrapper: write 1 to reset the block
constexpr uint32_t gccVoteGpll0 = 0x62018;    // gcc_gpll0 enable_reg, bit 0
// The touch controller is on QUPv3_0 SE4 (spi@990000, wrapper @9c0000), not on the
// wrap1 SE13 this probe first aimed at: the stock dtbo puts novatek@0 behind ts_cs_active
// = gpio19/qup4 and the base DTB's qupv3_se4_spi_active is gpio16-19/qup4.
constexpr uint32_t gccVoteEnable = 0x62008;   // enable_reg of every QUPv3 branch
constexpr uint32_t gccHaltMahb = 0x27004;     // gcc_qupv3_wrap0_m_ahb_clk
constexpr uint32_t gccHaltSahb = 0x27008;     // gcc_qupv3_wrap0_s_ahb_clk
constexpr uint32_t gccHaltS5 = 0x274dc;       // gcc_qupv3_wrap0_s4_clk (SE4)
constexpr uint32_t gccRcgS5 = 0x274e4;        // gcc_qupv3_wrap0_s4_clk_src (cmd, cfg, m, n)
constexpr uint32_t voteCore2x = 1u << 6, voteCore = 1u << 7, voteMahb = 1u << 8,
                   voteSahb = 1u << 9, voteS5 = 1u << 14;
constexpr uint32_t cbcrClkOff = 1u << 31;
constexpr uint32_t cbcrHwcg = 1u << 1;
// pinctrl-sm8450.c PINGROUP: gpio48-51 are muxed to qup13, and funcs[0] is gpio, so
// the qup13 function slot is 1. Drive 6 mA is the code the DT's drive-strength uses.
constexpr uint32_t tlmmStride = 0x1000;
constexpr unsigned tlmmFirstPin = 16, tlmmPins = 4, tlmmFuncQup13 = 1, tlmmDrive6mA = 2;
// The vendor node carries no reset line, only novatek,irq-gpio = <&tlmm 21 0x2001>, so the
// interrupt level is the cheapest proof of whether the die is running at all.
constexpr unsigned pinIrq = 21, tlmmWindowPins = 64;
// The touch node caps the bus at 9.6 MHz. Moving the SE13 RCG to TCXO (19.2 MHz, /1)
// keeps the GENI divider exact: 19.2 MHz / 2 = 9.6 MHz.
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

// RCG source rates: gcc_parent_map_0 indexes TCXO 19.2 MHz (0), GPLL0 main (1) and
// GPLL0 even (6). The divider field is half-integer encoded: rate = parent*2/(field+1).
uint64_t rcgRate(uint32_t cfg, uint32_t m, uint32_t n)
{
	static const uint64_t parent[8] = {tcxoHz, 600000000ull, 0, 0, 0, 0, 300000000ull, 0};
	uint64_t rate = parent[cfg & 7u];
	const uint32_t div = (cfg >> 8) & 0x1fu, mode = (cfg >> 12) & 3u;
	if (div) {
		rate = rate * 2 / (div + 1);
	}
	if (mode && n) {
		rate = rate * (m & 0xffffu) / (((~n) & 0xffffu) + (m & 0xffffu));
	}
	return rate;
}

struct Board {
	// One mapping for the whole clock-controller@100000 block: every register below is
	// addressed from that base, so a single window keeps the offsets absolute.
	Region gcc, tlmm, wrapper, se;
	struct geni_spi spi;
};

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

void selectTcxoClock(Board &b);

bool enableClocks(Board &b)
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
	// The SE13 RCG is off in the bootloader's state (C117: cmd bit 31 set), so its branch
	// cannot run until the root is on: select the TCXO parent before waiting.
	selectTcxoClock(b);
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
	const uint32_t bits = (tlmmFuncQup13 << 2) | (tlmmDrive6mA << 6);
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

void selectTcxoClock(Board &b)
{
	const uint32_t cfg = rd32(b.gcc.va, gccRcgS5 + 4);
	wr32(b.gcc.va, gccRcgS5 + 8, 0);                                    // M: no M/N mode
	wr32(b.gcc.va, gccRcgS5 + 12, 0);                                   // N
	wr32(b.gcc.va, gccRcgS5 + 4, (cfg & (1u << 20)) | (1u << 8));       // TCXO, divider 1
	wr32(b.gcc.va, gccRcgS5, 0x5);                                      // update | root enable | src 0
	const uint32_t rcfg = rd32(b.gcc.va, gccRcgS5 + 4);
	IOLog("yudi-spi: rcg cfg=%08x m=%08x n=%08x sclk=%llu\n", rcfg,
	      rd32(b.gcc.va, gccRcgS5 + 8), rd32(b.gcc.va, gccRcgS5 + 12),
	      static_cast<unsigned long long>(rcgRate(rcfg, 0, 0)));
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

// The message ring only keeps the tail of a long boot (this board's userland logs a
// sandbox denial per property read), so the probe's verdict has to keep reappearing at
// the end of the ring or it is lost by the time the device is read.
struct SpiVerdict {
	volatile uint32_t irqCtl, irqLevel, count, stage, miso, cs, clk, mosi, edges;
	volatile int32_t rc[2];
	volatile uint32_t id[2][6];
	// Stage 10: the last THP frame the controller announced, so the beacon still carries
	// the touch verdict after the ring has wrapped.
	volatile uint32_t frameCounter, frameType, frames;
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
		if (verdict.frames) {
			IOLog("yudi-spi: beacon frames=%u counter=%u type=%u\n", verdict.frames,
			      verdict.frameCounter, verdict.frameType);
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

// Mode 0, MSB first, about 250 kHz at one microsecond per half period. IODelay(1) is rounded
// up by the platform, which is what held the bulk write at ~26 kbit/s (62 s for 200 KiB)
// while the vendor's own driver runs the same part at 9.6 MHz. A write-only transfer
// therefore spins instead of calling IODelay: the pad writes are already tens of nanoseconds
// apart and the chip is rated for 9.6 MHz. Reads keep the slow timing, their sampling depends
// on it.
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
			IODelay(1);
			pinOut(*b, clk, true);
			IODelay(1);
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
	io.bus.xfer = padXfer;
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
	const struct nvt_map *map = chip.map;
	unsigned zeroDlmArg = 0;
	const bool zeroDlm = bootArg("yudi-nvt-dlm-zero", &zeroDlmArg) && zeroDlmArg;
	if (zeroDlm) {
		io.fw.part[1].crc = 0x169254b1u;      // CRC over 82056 zero bytes, same algorithm
		IOLog("yudi-spi: dl experiment dlm-zero golden=169254b1\n");
		yudi_log_flush_wait("spi");
	}
	nvtWriteByte(io, "reset", chip.swrst_sif, 0x69);
	// The reset is the one write the whole flashless handshake depends on; 0x69 must read back
	// or the chip never entered its bootloader and everything below talks to a dead bus.
	nvtLogRead(io, "reset", chip.swrst_sif, 1);
	IOSleep(5);
	unsigned probeArg = 0;
	if (bootArg("yudi-nvt-probe", &probeArg) && probeArg) {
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
	struct nvt_fw_info info;
	int rc = nvt_get_fw_info(&chip, &info);
	IOLog("yudi-spi: fw info rc=%d ver=%02x type=%02x grid=%ux%u abs=%ux%u pid=%04x defaulted=%d\n",
	      rc, info.fw_ver, info.fw_type, info.x_num, info.y_num, info.abs_x_max,
	      info.abs_y_max, info.pid, info.defaulted);
	yudi_log_flush_wait("spi");
	rc = nvt_set_custom_cmd(&chip, 0x19, 0x00);
	nvtLogRead(io, "cmd19", map->event_buf + 0x50, 1);
	IOLog("yudi-spi: scan baseline rc=%d\n", rc);
	rc = nvt_set_doze_delay(&chip, 120);
	IOLog("yudi-spi: scan doze rc=%d\n", rc);
	rc = nvt_set_custom_cmd(&chip, 0x01, 0x02);
	nvtLogRead(io, "cmd01", map->event_buf + 0x50, 1);
	IOLog("yudi-spi: scan doze-mode rc=%d\n", rc);
	yudi_log_flush_wait("spi");
	IOSleep(300);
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
	for (unsigned i = 0; i < 300 && frames < 5; ++i) {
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
	unsigned hz = defaultHz, mode = 0, ident = 1;
	bootArg("yudi-spi-hz", &hz);
	bootArg("yudi-spi-mode", &mode);
	bootArg("yudi-spi-ident", &ident);
	if (hz < 100000 || hz > 50000000) {
		hz = defaultHz;
	}
	IOLog("yudi-spi: stage=%u hz=%u mode=%u ident=%u\n", stage, hz, mode, ident);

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
	if (stage < 2) {
		IOLog("yudi-spi: done stage=1\n");
		return;
	}
	if (!enableClocks(board)) {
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
	if (stage >= 7) {
		// The bootloader leaves SE4 running a non-FIFO firmware (if_disable=1, fw 1.2),
		// which is why the library refuses to init it. A wrapper soft reset returns the
		// block to its power-on personality; read_info below then tells whether the FIFO
		// interface came back.
		const uint32_t before = rd32(board.wrapper.va, qupSwReset);
		wr32(board.wrapper.va, qupSwReset, before | 1u);
		ioDelayUs(reinterpret_cast<void *>(board.wrapper.va), 2000);
		wr32(board.wrapper.va, qupSwReset, before & ~1u);
		ioDelayUs(reinterpret_cast<void *>(board.wrapper.va), 2000);
		IOLog("yudi-spi: swreset before=%08x after=%08x\n", before,
		      rd32(board.wrapper.va, qupSwReset));
		yudi_log_flush_wait("spi");
	}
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
	rc = geni_spi_init(&board.spi);
	IOLog("yudi-spi: init rc=%d fifo_disabled=%d\n", rc, board.spi.info.fifo_disabled);
	if (rc && stage < 7) {
		IOLog("yudi-spi: done stage=3 (engine refused; FIFO_IF_DISABLE needs the DMA path)\n");
		return;
	}
	if (rc) {
		// Stage 7 keeps going: the same pins are read by hand further down, so a FIFO
		// interface that stays disabled no longer ends the probe.
		IOLog("yudi-spi: engine refused, falling back to the pin-level read\n");
	}
	rc = geni_spi_set_clock(&board.spi, hz, tcxoHz, 0);
	IOLog("yudi-spi: clock rc=%d\n", rc);
	if (!rc) {
		rc = geni_spi_setup(&board.spi, mode, 0);
		IOLog("yudi-spi: setup rc=%d\n", rc);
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
	if (stage >= 4) {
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
	if (stage >= 5) {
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
	if (stage >= 6) {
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
	if (stage >= 8) {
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
		// Same pads, same order the identification used; the download owns the bus from
		// here, so nothing else may touch these pins.
		static const BitbangPins order = {16, 17, 18, 19};
		bitbangPins = order;
		pinCtl(board, pinMiso, pinCtlInput);
		pinCtl(board, pinMosi, pinCtlOutput);
		pinCtl(board, pinClk, pinCtlOutput);
		pinCtl(board, pinCs, pinCtlOutput);
#if defined(YUDI_SPI_WITH_NVT) && defined(YUDI_SPI_WITH_FW)
		NvtIo io;
		if (nvtOpen(board, io)) {
			const bool downloaded = nvtDownload(io);
			if (downloaded && stage >= 10) {
				verdict.frames = nvtFrames(board, io) ? 1u : 0u;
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
