// SPDX-License-Identifier: BSD-2-Clause-Patent
// C191: read-only Nanosic 803 keyboard-cover bring-up for yudi.
//
// Stock yudi has nanosic@4c on QUPv3 wrap1 SE5 (global SE13, i2c@a94000):
// GPIO48/49 qup13 SDA/SCL, data IRQ GPIO50, status/wake GPIO46, reset GPIO83,
// sleep GPIO42 and lid/table Hall inputs GPIO10/23. This stage deliberately
// does not download firmware, authenticate, drive reset/sleep or publish HID.
// It polls 68-byte frames and reports their type and measured touchpad ranges.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <kern/thread.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "GeniI2c.h"
#include "NanosicFrame.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void yudi_keyboard_cover_input(const uint8_t *report, uint32_t length);

namespace {

constexpr uint64_t kGccBase = 0x00100000;
constexpr uint64_t kGccSize = 0x70000;
constexpr uint64_t kSeBase = 0x00a94000;
constexpr uint64_t kSeSize = 0x4000;
constexpr uint64_t kTlmmBase = 0x0f100000;
constexpr uint64_t kTlmmSize = 0x60000;  // GPIO83 reset control at +0x53000.
// apps_rsc drv-2 from the yudi runtime DT: reg 0x17a20000, TCS offset 0xd00.
// cmd-db on this device reports ldoc12=0x42e00 and ldoc13=0x41500.
constexpr uint64_t kRscBase = 0x17a20000;
constexpr uint64_t kRscSize = 0x10000;
constexpr uint32_t kTcsOffset = 0xd00;
constexpr uint32_t kTcsStride = 672;
constexpr uint32_t kCmdStride = 20;
constexpr uint32_t kRscIrqClear = 0x08;
constexpr uint32_t kRscWaitComplete = 0x10;
constexpr uint32_t kRscControl = 0x14;
constexpr uint32_t kRscCmdEnable = 0x1c;
constexpr uint32_t kRscCmdMsgid = 0x30;
constexpr uint32_t kRscCmdAddr = 0x34;
constexpr uint32_t kRscCmdData = 0x38;
constexpr uint32_t kRscCmdStatus = 0x3c;
constexpr uint32_t kTcsAmcEnable = 1u << 16;
constexpr uint32_t kTcsAmcTrigger = 1u << 24;
constexpr uint32_t kTcsTrigger = kTcsAmcTrigger | kTcsAmcEnable;
constexpr uint32_t kCmdMsgid = 8u | (1u << 8) | (1u << 16);
constexpr uint32_t kCmdStatusComplete = 1u << 16;
constexpr uint32_t kLdo12Addr = 0x42e00;  // pm8350c_l12, dvdd 1.8 V.
constexpr uint32_t kLdo13Addr = 0x41500;  // pm8350c_l13, vdd 2.7 V.
constexpr uint32_t kLdoModeIdle = 4;      // PMIC5 LDO LPM; stock init-mode=4.
constexpr uint32_t kGccVote = 0x62008;
constexpr uint32_t kVoteCore2x = 1u << 18;
constexpr uint32_t kVoteCore = 1u << 19;
constexpr uint32_t kVoteMahb = 1u << 20;
constexpr uint32_t kVoteSahb = 1u << 21;
constexpr uint32_t kVoteSe5 = 1u << 27;
constexpr uint32_t kRcgSe5 = 0x28618;
constexpr uint32_t kHaltSe5 = 0x28610;
constexpr uint32_t kHaltMahb = 0x28004;
constexpr uint32_t kHaltSahb = 0x28008;
constexpr uint32_t kHaltCore = 0x33140;
constexpr uint32_t kHaltCore2x = 0x3314c;
constexpr uint32_t kTlmmStride = 0x1000;
constexpr uint32_t kI2cFunction = (1u << 2) | (2u << 6) | 3u;  // qup13, 2 mA, pull-up.
constexpr uint32_t kResetGpio = 83;
constexpr uint32_t kSleepGpio = 42;
constexpr uint32_t kStatusGpio = 46;
constexpr uint32_t kIrqGpio = 50;
constexpr uint32_t kGpioOutput = (1u << 9);
constexpr uint32_t kGpioOutputHigh = (1u << 1);
constexpr uint32_t kPollUs = 10;
constexpr uint32_t kDeadlineMs = 40;
constexpr uint32_t kReadIntervalMs = 20;
constexpr uint32_t kStatusInterval = 500;

struct Window {
	IOMemoryMap *map;
	volatile uint32_t *va;
};

Window gGcc, gSe, gTlmm, gRsc;
GeniI2c gBus = {};
uint32_t gReads, gOk, gBad, gFailed;
uint32_t gKinds[4], gLastSequence, gRawDumps;
uint8_t gPreviousReport[NANOSIC_FRAME_BYTES - 2];
int32_t gMinX = -1, gMaxX = -1, gMinY = -1, gMaxY = -1;

uint32_t rd(volatile uint32_t *base, uint32_t reg)
{
	return base[reg / 4];
}

void wr(volatile uint32_t *base, uint32_t reg, uint32_t value)
{
	base[reg / 4] = value;
	__asm__ volatile("dsb sy" ::: "memory");
}

uint32_t ioRead(void *, uint32_t reg)
{
	return rd(gSe.va, reg);
}

void ioWrite(void *, uint32_t reg, uint32_t value)
{
	wr(gSe.va, reg, value);
}

bool mapWindow(Window &window, uint64_t base, uint64_t size)
{
	IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
	window.map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
	if (memory) {
		memory->release();
	}
	window.va = window.map ? reinterpret_cast<volatile uint32_t *>(window.map->getVirtualAddress()) : nullptr;
	return window.va != nullptr;
}

void logEngineSnapshot(const char *tag)
{
	IOLog("yudi-keyboard: regs %s phase=%u irq=%08x en=%08x se-en=%08x "
	      "cmd0=%08x ctrl=%08x txlen=%08x rxlen=%08x txstat=%08x rxstat=%08x "
	      "txwm=%08x rxwm=%08x rxrfr=%08x clk=%08x if=%08x "
	      "status40=%08x ios908=%08x\n",
	      tag, gBus.phase, rd(gSe.va, GENI_M_IRQ_STATUS), rd(gSe.va, GENI_M_IRQ_EN),
	      rd(gSe.va, GENI_SE_IRQ_EN), rd(gSe.va, GENI_M_CMD0),
	      rd(gSe.va, GENI_M_CMD_CTRL), rd(gSe.va, GENI_TX_LEN),
	      rd(gSe.va, GENI_RX_LEN), rd(gSe.va, GENI_TX_FIFO_STATUS),
	      rd(gSe.va, GENI_RX_FIFO_STATUS), rd(gSe.va, GENI_TX_WATERMARK),
	      rd(gSe.va, GENI_RX_WATERMARK), rd(gSe.va, GENI_RX_RFR_WATERMARK),
	      rd(gSe.va, GENI_CLK_CFG), rd(gSe.va, GENI_IF_DISABLE),
	      rd(gSe.va, 0x40), rd(gSe.va, 0x908));
}

int runTransfer(int rc, bool traceFirst)
{
	if (rc) {
		return GeniFailed;
	}
	if (traceFirst) {
		logEngineSnapshot("started");
	}
	const uint32_t polls = kDeadlineMs * 1000 / kPollUs;
	for (uint32_t i = 0; i < polls; ++i) {
		const int result = geni_i2c_poll(&gBus);
		if (result != GeniPending) {
			if (traceFirst) {
				IOLog("yudi-keyboard: first poll done i=%u result=%d\n", i, result);
				logEngineSnapshot("done");
			}
			return result;
		}
		if (traceFirst && (i == 100 || i == 1000 || i == 3000)) {
			IOLog("yudi-keyboard: first wait i=%u\n", i);
			logEngineSnapshot("waiting");
		}
		IODelay(kPollUs);
	}
	if (traceFirst) {
		logEngineSnapshot("before-timeout");
	}
	geni_i2c_timeout(&gBus);
	if (traceFirst) {
		logEngineSnapshot("after-timeout-call");
	}
	for (uint32_t i = 0; i < polls; ++i) {
		const int result = geni_i2c_poll(&gBus);
		if (result != GeniPending) {
			if (traceFirst) {
				IOLog("yudi-keyboard: first cancel done i=%u result=%d\n", i, result);
				logEngineSnapshot("cancel-done");
			}
			return result;
		}
		IODelay(kPollUs);
	}
	if (traceFirst) {
		logEngineSnapshot("failed");
	}
	return GeniFailed;
}

uint32_t tcsReg(unsigned tcs, unsigned command, uint32_t reg)
{
	return kTcsOffset + tcs * kTcsStride + command * kCmdStride + reg;
}

int rpmhRegulatorWrite(unsigned tcs, uint32_t address, uint32_t data)
{
	volatile uint32_t *base = gRsc.va;
	wr(base, tcsReg(tcs, 0, kRscWaitComplete), 1u);
	wr(base, tcsReg(tcs, 0, kRscCmdMsgid), kCmdMsgid);
	wr(base, tcsReg(tcs, 0, kRscCmdAddr), address);
	wr(base, tcsReg(tcs, 0, kRscCmdData), data);
	wr(base, tcsReg(tcs, 0, kRscCmdEnable), 1u);
	wr(base, tcsReg(tcs, 0, kRscControl), kTcsTrigger);
	for (unsigned i = 0; i < 5000; ++i) {
		const uint32_t status = rd(base, tcsReg(tcs, 0, kRscCmdStatus));
		if (status & kCmdStatusComplete) {
			wr(base, tcsReg(tcs, 0, kRscCmdEnable), 0);
			wr(base, tcsReg(tcs, 0, kRscWaitComplete), 0);
			wr(base, kTcsOffset + kRscIrqClear, 1u << tcs);
			wr(base, tcsReg(tcs, 0, kRscControl), 0);
			IOLog("yudi-keyboard: rpmh tcs=%u addr=%05x data=%u status=%08x ok\n",
			      tcs, address, data, status);
			return 0;
		}
		IODelay(100);
	}
	IOLog("yudi-keyboard: rpmh timeout tcs=%u addr=%05x control=%08x status=%08x\n",
	      tcs, address, rd(base, tcsReg(tcs, 0, kRscControl)),
	      rd(base, tcsReg(tcs, 0, kRscCmdStatus)));
	return -1;
}

bool powerKeyboardSupplies()
{
	if (!gRsc.va) {
		return false;
	}
	for (unsigned tcs = 0; tcs < 3; ++tcs) {
		const uint32_t control = rd(gRsc.va, tcsReg(tcs, 0, kRscControl));
		const uint32_t enabled = rd(gRsc.va, tcsReg(tcs, 0, kRscCmdEnable));
		IOLog("yudi-keyboard: rpmh probe tcs=%u control=%08x enable=%08x status=%08x\n",
		      tcs, control, enabled, rd(gRsc.va, tcsReg(tcs, 0, kRscCmdStatus)));
		if ((control & kTcsAmcTrigger) || enabled) {
			continue;
		}
		// VRM register indices: mv +0, en +4, mode +8. Match the stock
		// qcom,init-voltage, qcom,init-mode=4 and consumer enable sequence.
		if (rpmhRegulatorWrite(tcs, kLdo12Addr, 1800) ||
		    rpmhRegulatorWrite(tcs, kLdo12Addr + 8, kLdoModeIdle) ||
		    rpmhRegulatorWrite(tcs, kLdo12Addr + 4, 1) ||
		    rpmhRegulatorWrite(tcs, kLdo13Addr, 2700) ||
		    rpmhRegulatorWrite(tcs, kLdo13Addr + 8, kLdoModeIdle) ||
		    rpmhRegulatorWrite(tcs, kLdo13Addr + 4, 1)) {
			return false;
		}
		IOSleep(20);
		IOLog("yudi-keyboard: supplies-on io48=%u io49=%u status46=%u irq50=%u reset83=%u\n",
		      rd(gTlmm.va, 48 * kTlmmStride + 4) & 1u,
		      rd(gTlmm.va, 49 * kTlmmStride + 4) & 1u,
		      rd(gTlmm.va, 46 * kTlmmStride + 4) & 1u,
		      rd(gTlmm.va, 50 * kTlmmStride + 4) & 1u,
		      rd(gTlmm.va, 83 * kTlmmStride + 4) & 1u);
		return true;
	}
	IOLog("yudi-keyboard: no idle ACTIVE TCS; supplies not voted\n");
	return false;
}

void driveOutput(unsigned gpio, bool high)
{
	volatile uint32_t *ctl = const_cast<volatile uint32_t *>(gTlmm.va) + gpio * (kTlmmStride / 4);
	volatile uint32_t *io = ctl + 1;  // TLMM IO register is +4 bytes.
	wr(gTlmm.va, gpio * kTlmmStride, kGpioOutput | (2u << 6));
	*io = high ? kGpioOutputHigh : 0u;
	__asm__ volatile("dsb sy" ::: "memory");
}

void powerController()
{
	// nanosic_driver/nano_gpio.c: reset and sleep active low, both low while
	// supplies settle; reset high after 2 ms and sleep high after another 2 ms.
	driveOutput(kSleepGpio, false);
	driveOutput(kResetGpio, false);
	IOSleep(10);
	driveOutput(kResetGpio, true);
	IOSleep(20);
	driveOutput(kSleepGpio, true);
	IOSleep(20);
	IOLog("yudi-keyboard: power reset=%08x sleep=%08x status=%08x irq=%08x\n",
	      rd(gTlmm.va, kResetGpio * kTlmmStride + 4),
	      rd(gTlmm.va, kSleepGpio * kTlmmStride + 4),
	      rd(gTlmm.va, kStatusGpio * kTlmmStride + 4),
	      rd(gTlmm.va, kIrqGpio * kTlmmStride + 4));
}

struct CoverPointerState {
	uint8_t valid;
	uint8_t active[3];
	uint8_t ids[3];
	uint16_t x[3], y[3];
	uint8_t buttons;
};

int clampPointerDelta(int value)
{
	if (value > 127) return 127;
	if (value < -127) return -127;
	return value;
}

unsigned coverPointerReport(CoverPointerState *state, const uint8_t *in, uint8_t out[8])
{
	unsigned count = 0;
	unsigned touching = 0;
	int totalDx = 0, totalDy = 0;
	for (unsigned i = 0; i < 3; ++i) {
		const uint8_t *slot = in + 2 + 6 * i;
		const bool active = (slot[0] & 5u) == 5u;  // tip + confidence
		if (active) {
			++touching;
		}
		if (state->valid && active && state->active[i] && state->ids[i] == slot[1]) {
			const unsigned x = slot[2] | (slot[3] << 8);
			const unsigned rawY = slot[4] | (slot[5] << 8);
			const unsigned y = rawY < 1799 ? 1799 - rawY : 0;
			totalDx += static_cast<int>(x) - state->x[i];
			totalDy += static_cast<int>(y) - state->y[i];
			++count;
		}
	}
	for (unsigned i = 0; i < 3; ++i) {
		const uint8_t *slot = in + 2 + 6 * i;
		state->active[i] = (slot[0] & 5u) == 5u;
		state->ids[i] = slot[1];
		state->x[i] = slot[2] | (slot[3] << 8);
		const unsigned rawY = slot[4] | (slot[5] << 8);
		state->y[i] = rawY < 1799 ? 1799 - rawY : 0;
	}
	state->valid = 1;
	out[0] = 0x1a;
	out[1] = in[1] & 3u;  // physical left/right buttons
	const unsigned buttonsChanged = out[1] != state->buttons;
	state->buttons = out[1];
	out[2] = out[3] = 0;
	out[4] = out[5] = out[6] = out[7] = 0;
	if (touching == 0) {
		if (!buttonsChanged) return 0;
		return 8;  // physical button press/release without a contacting finger
	}
	if (touching >= 2) {
		// Two-finger vertical travel becomes wheel. 48 controller counts per step.
		const int steps = totalDy / 48;
		if (!steps && !buttonsChanged) return 0;
		out[6] = static_cast<uint8_t>(clampPointerDelta(steps));
		return 8;
	}
	if (count == 1 && (totalDx || totalDy)) {
		out[2] = static_cast<uint8_t>(clampPointerDelta(totalDx));
		out[4] = static_cast<uint8_t>(clampPointerDelta(totalDy));
		out[3] = out[5] = 0xff;  // sign extension for X/Y 16-bit fields
		if (totalDx >= 0) out[3] = 0;
		if (totalDy >= 0) out[5] = 0;
		return 8;
	}
	if (buttonsChanged) {
		return 8;
	}
	return 0;
}

void recordTouchpad(const uint8_t *report)
{
	// 21-byte HID report: ID, button byte, three 6-byte finger slots, count.
	for (unsigned i = 0; i < 3; ++i) {
		const uint8_t *finger = report + 2 + 6 * i;
		if (!(finger[0] & 1u)) {
			continue;
		}
		const int x = finger[2] | (finger[3] << 8);
		const int y = finger[4] | (finger[5] << 8);
		if (gMinX < 0 || x < gMinX) gMinX = x;
		if (gMaxX < 0 || x > gMaxX) gMaxX = x;
		if (gMinY < 0 || y < gMinY) gMinY = y;
		if (gMaxY < 0 || y > gMaxY) gMaxY = y;
	}
}

void forwardInputReport(void *context, const uint8_t *report, uint32_t length)
{
	const unsigned kind = report[0];
	if (kind == 0x05 || kind == 0x06 || kind == 0x02 || kind == 0x19) {
		++gOk;
		++gKinds[kind == 0x05 ? 0 : kind == 0x06 ? 1 : kind == 0x02 ? 2 : 3];
		if (kind == 0x19) {
			recordTouchpad(report);
		}
		if (gOk <= 20 || (gOk % 1000) == 0) {
			IOLog("yudi-keyboard: input=%u id=%02x len=%u raw=%02x%02x%02x%02x\n",
			      gOk, kind, length, report[0], report[1], report[2], report[3]);
		}
	}
	if (kind == 0x05) {
		yudi_keyboard_cover_input(report, length);
	} else if (kind == 0x19) {
		if (context) {
			CoverPointerState *state = static_cast<CoverPointerState *>(context);
			uint8_t pointer[8];
			const unsigned pointerLength = coverPointerReport(state, report, pointer);
			if (pointerLength) {
				yudi_keyboard_cover_input(pointer, pointerLength);
			}
		} else {
			uint8_t transformed[NANOSIC_TOUCHPAD_BYTES];
			nanosic_touchpad_report(report, transformed);
			yudi_keyboard_cover_input(transformed, sizeof transformed);
		}
	}
}

void keyboardThread(void *, wait_result_t)
{
	unsigned enabled = 0;
	if ((!PE_parse_boot_argn("yudi-kb", &enabled, sizeof enabled) &&
	     !PE_parse_boot_argn("yudi-keyboard", &enabled, sizeof enabled)) || !enabled) {
		return;
	}
	IOLog("yudi-keyboard: C191 read-only probe start (delayed 25 s)\n");
	IOSleep(25000);
	IOLog("yudi-keyboard: stage map gcc\n");
	if (!mapWindow(gGcc, kGccBase, kGccSize)) {
		return;
	}
	IOLog("yudi-keyboard: stage map se\n");
	if (!mapWindow(gSe, kSeBase, kSeSize)) {
		return;
	}
	IOLog("yudi-keyboard: stage map tlmm\n");
	if (!mapWindow(gTlmm, kTlmmBase, kTlmmSize)) {
		return;
	}
	IOLog("yudi-keyboard: stage map rsc\n");
	if (!mapWindow(gRsc, kRscBase, kRscSize)) {
		return;
	}
	IOLog("yudi-keyboard: stage regs\n");
	IOLog("yudi-keyboard: before vote se@a94000 fw=%08x if=%08x rcg=%08x vote=%08x "
	      "gpio48=%08x gpio49=%08x gpio50=%08x gpio83=%08x\n",
	      rd(gSe.va, GENI_FW_REVISION), rd(gSe.va, GENI_IF_DISABLE),
	      rd(gGcc.va, kRcgSe5), rd(gGcc.va, kGccVote),
	      rd(gTlmm.va, 48 * kTlmmStride), rd(gTlmm.va, 49 * kTlmmStride),
	      rd(gTlmm.va, 50 * kTlmmStride), rd(gTlmm.va, 83 * kTlmmStride));
	if (!powerKeyboardSupplies()) {
		IOLog("yudi-keyboard: keyboard supplies unavailable; stopping before GPIO/I2C setup\n");
		return;
	}

	wr(gGcc.va, kGccVote,
	   rd(gGcc.va, kGccVote) | kVoteCore2x | kVoteCore | kVoteMahb | kVoteSahb | kVoteSe5);
	// Select TCXO 19.2 MHz, then use the same 100 kHz counter table as sheng:
	// divider 7, high 10, low 12, cycle 26.
	wr(gGcc.va, kRcgSe5 + 8, 0);
	wr(gGcc.va, kRcgSe5 + 12, 0);
	wr(gGcc.va, kRcgSe5 + 4, (rd(gGcc.va, kRcgSe5 + 4) & (1u << 20)) | 1u);
	wr(gGcc.va, kRcgSe5, 0x5);
	for (unsigned i = 0; i < 100 && (rd(gGcc.va, kRcgSe5) & 1u); ++i) {
		IODelay(10);
	}
	wr(gTlmm.va, 48 * kTlmmStride,
	   (rd(gTlmm.va, 48 * kTlmmStride) & ~((7u << 2) | 3u | (7u << 6))) | kI2cFunction);
	wr(gTlmm.va, 49 * kTlmmStride,
	   (rd(gTlmm.va, 49 * kTlmmStride) & ~((7u << 2) | 3u | (7u << 6))) | kI2cFunction);
	IOLog("yudi-keyboard: mux gpio48=%08x io48=%08x gpio49=%08x io49=%08x "
	      "rcg-cmd=%08x rcg-cfg=%08x\n",
	      rd(gTlmm.va, 48 * kTlmmStride), rd(gTlmm.va, 48 * kTlmmStride + 4),
	      rd(gTlmm.va, 49 * kTlmmStride), rd(gTlmm.va, 49 * kTlmmStride + 4),
	      rd(gGcc.va, kRcgSe5), rd(gGcc.va, kRcgSe5 + 4));
	powerController();
	// Same engine setup as the verified sheng cover: ungate the serial/DMA clocks,
	// force the default output state and select the RCG level (0 in non-DFS mode).
	wr(gSe.va, 0x28, rd(gSe.va, 0x28) | 0x7fu);
	wr(gSe.va, 0xe30, rd(gSe.va, 0xe30) | 0xfu);
	wr(gSe.va, 0x24, 0x7fu);
	wr(gSe.va, 0x20, 1u);
	wr(gSe.va, 0xe18, 0);
	wr(gSe.va, 0x7c, 0);
	wr(gSe.va, GENI_CLK_CFG, (7u << 4) | 1u);
	wr(gSe.va, GENI_SCL_COUNTERS, (10u << 20) | (12u << 10) | 26u);
	IOLog("yudi-keyboard: halts se5=%08x mahb=%08x sahb=%08x core=%08x core2x=%08x "
	      "rcg=%08x cfg=%08x clk=%08x scl=%08x\n",
	      rd(gGcc.va, kHaltSe5), rd(gGcc.va, kHaltMahb), rd(gGcc.va, kHaltSahb),
	      rd(gGcc.va, kHaltCore), rd(gGcc.va, kHaltCore2x), rd(gGcc.va, kRcgSe5),
	      rd(gGcc.va, kRcgSe5 + 4), rd(gSe.va, GENI_CLK_CFG),
	      rd(gSe.va, GENI_SCL_COUNTERS));

	GeniIo io = {ioRead, ioWrite, nullptr};
	uint32_t config = 0;
	if (geni_i2c_prepare(&gBus, &io, NANOSIC_I2C_ADDRESS, &config)) {
		IOLog("yudi-keyboard: GENI I2C prepare failed config=%08x fw=%08x if=%08x\n",
		      config, rd(gSe.va, GENI_FW_REVISION), rd(gSe.va, GENI_IF_DISABLE));
		return;
	}
	IOSleep(50);
	IOLog("yudi-keyboard: GENI I2C ready config=%08x ios908=%08x status40=%08x "
	      "io48=%u io49=%u\n", config, rd(gSe.va, 0x908), rd(gSe.va, 0x40),
	      rd(gTlmm.va, 48 * kTlmmStride + 4) & 1u,
	      rd(gTlmm.va, 49 * kTlmmStride + 4) & 1u);
	if ((rd(gSe.va, 0x908) & 3u) != 3u) {
		IOLog("yudi-keyboard: SCL/SDA not high; refusing to start a transfer\n");
		return;
	}

	IOSleep(350);
	unsigned pointerMode = 0;
	PE_parse_boot_argn("yudi-kb", &pointerMode, sizeof pointerMode);
	if (pointerMode == 2) {
		IOLog("yudi-keyboard: relative pointer mode (yudi-kb=2)\n");
	}
	CoverPointerState pointerState = {};
	uint8_t command = NANOSIC_I2C_ADDRESS;
	for (;;) {
		uint8_t frame[NANOSIC_FRAME_BYTES] = {};
		++gReads;
		const bool first = gReads <= 3;
		if (gReads > 1) {
			geni_i2c_prepare(&gBus, &io, NANOSIC_I2C_ADDRESS, &config);
		}
		int start = 0;
		const char *kind = "register-read";
		if (gReads == 1) {
			start = geni_i2c_start_write_buffer(&gBus, &command, 1);
			kind = "write-0x4c";
		} else if (gReads == 2) {
			start = geni_i2c_start_direct_read_buffer(&gBus, frame, sizeof frame);
			kind = "direct-read68";
		} else {
			start = geni_i2c_start_read_buffer(
			    &gBus, &command, 1, frame, sizeof frame);
		}
		const bool shouldLogTrial = gReads <= 3 || (gReads % 500) == 0;
		if (shouldLogTrial) {
			IOLog("yudi-keyboard: trial=%u %s start=%d\n", gReads, kind, start);
		}
		if (start) {
			IOLog("yudi-keyboard: start failed rc=%d\n", start);
			return;
		}
		const int result = runTransfer(start, first);
		if (result == GeniDone && gReads >= 2) {
			const bool changed = memcmp(gPreviousReport, frame + 2, sizeof gPreviousReport) != 0;
			if ((gReads <= 3 || (changed && gRawDumps < 40)) && gRawDumps < 48) {
				for (unsigned offset = 0; offset < NANOSIC_FRAME_BYTES; offset += 16) {
					const unsigned remaining = NANOSIC_FRAME_BYTES - offset;
					IOLog("yudi-keyboard: raw read=%u +%02x "
					      "%02x%02x%02x%02x%02x%02x%02x%02x "
					      "%02x%02x%02x%02x%02x%02x%02x%02x\n", gReads, offset,
					      frame[offset + 0], remaining > 1 ? frame[offset + 1] : 0,
					      remaining > 2 ? frame[offset + 2] : 0, remaining > 3 ? frame[offset + 3] : 0,
					      remaining > 4 ? frame[offset + 4] : 0, remaining > 5 ? frame[offset + 5] : 0,
					      remaining > 6 ? frame[offset + 6] : 0, remaining > 7 ? frame[offset + 7] : 0,
					      remaining > 8 ? frame[offset + 8] : 0, remaining > 9 ? frame[offset + 9] : 0,
					      remaining > 10 ? frame[offset + 10] : 0, remaining > 11 ? frame[offset + 11] : 0,
					      remaining > 12 ? frame[offset + 12] : 0, remaining > 13 ? frame[offset + 13] : 0,
					      remaining > 14 ? frame[offset + 14] : 0, remaining > 15 ? frame[offset + 15] : 0);
				}
				++gRawDumps;
			}
			memcpy(gPreviousReport, frame + 2, sizeof gPreviousReport);
		}
		if (result == GeniDone) {
			const int reports = nanosic_walk_reports(
			    frame, sizeof frame, forwardInputReport,
			    pointerMode == 2 ? &pointerState : nullptr);
			if (reports < 0) {
				++gBad;
				if (gBad <= 12) {
					IOLog("yudi-keyboard: bad frame rc=%d "
					      "%02x%02x%02x%02x%02x%02x%02x%02x\n",
					      reports, frame[0], frame[1], frame[2], frame[3],
					      frame[4], frame[5], frame[6], frame[7]);
				}
			}
		} else {
			++gFailed;
			if (gFailed <= 12 || (gFailed % 500) == 0) {
				IOLog("yudi-keyboard: read failed=%u phase=%u status=%08x error=%u "
				      "irq=%08x cmd=%08x tx=%08x rx=%08x\n",
				      gFailed, gBus.phase, gBus.error_status, gBus.error,
				      rd(gSe.va, GENI_M_IRQ_STATUS), rd(gSe.va, GENI_M_CMD0),
				      rd(gSe.va, GENI_TX_FIFO_STATUS), rd(gSe.va, GENI_RX_FIFO_STATUS));
			}
		}
		if ((gReads % kStatusInterval) == 0) {
			IOLog("yudi-keyboard: status reads=%u ok=%u bad=%u failed=%u "
			      "key=%u consumer=%u mouse=%u touch=%u "
			      "x=%d..%d y=%d..%d seq=%u\n",
			      gReads, gOk, gBad, gFailed, gKinds[0], gKinds[1],
			      gKinds[2], gKinds[3], gMinX, gMaxX, gMinY, gMaxY,
			      gLastSequence);
		}
		IOSleep(kReadIntervalMs);
	}
}

}  // namespace

extern "C" kern_return_t yudi_keyboard_probe(void)
{
	thread_t thread = nullptr;
	const kern_return_t status = kernel_thread_start(keyboardThread, nullptr, &thread);
	if (status == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
	return status;
}
