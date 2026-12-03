// SPDX-License-Identifier: BSD-2-Clause-Patent
// yudi panel backlight: two Kinetic KTZ8866 controllers at I2C address 0x11, one on
// QUPv3_0 SE1 (i2c@984000, GIC SPI 602) and one on QUPv3_0 SE5 (i2c@994000, SPI 606).
// Both receive the same 11-bit level in BL_BRT_LSB (0x04, bits 2:0) and BL_BRT_MSB
// (0x05), as the mainline ktz8866 driver writes it. The hardware description is the
// stock yudi dtbo: fragment@110 targets qupv3_se1_i2c with hwen GPIO6, enp GPIO66,
// enn GPIO53, panelid GPIO75; fragment@111 targets qupv3_se5_i2c for the second chip.
//
// The engines are adopted from the boot loader: their firmware, source clock and SCL
// timing are kept when they are already running (the panel is lit through the splash),
// and only a clock that reads off is configured from the mainline 19.2 MHz table
// (400 kHz: div 2, high 5, low 11, cycle 22). No GPIO is driven: the boot loader leaves
// the panel enabled, and this file only reports the pad state it finds.
//
// Ported from UniXNU-sheng package/AppleARMBacklight.cpp (BSD-2-Clause-Patent) and
// package/GeniI2c.c, with the lid, sleep/wake and interrupt-attach paths removed. The
// service impersonates AppleARMBacklight (the class AppleARMPlatform defines) so
// CoreBrightness finds it, and names backboardd in NativeSandboxGrantProcess so the
// sandbox lets it set brightness/FadePeriod.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOWorkLoop.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <kern/clock.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>

#include "GeniI2c.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void yudi_backlight_static_init(void) __asm__("__GLOBAL__sub_I_YudiBacklight.cpp");

namespace {

// SM8450/SM8475 GCC: QUPv3_0 branch enable register 0x62008 (mainline gcc-sm8450.c:
// m_ahb 6, s_ahb 7, core 8, core_2x 9, SE1 11, SE5 15); branch halt registers follow
// the same file, and the two AHB branches run under hardware clock gating.
constexpr uint64_t kGcc = 0x100000;
constexpr uint32_t kGccSize = 0x70000;
constexpr uint32_t kGccVote = 0x62008;
constexpr uint32_t kGccGpll0 = 0x62018;
constexpr uint32_t kGccGpll0Mode = 0x0;
constexpr uint32_t kHaltMahb = 0x27004, kHaltSahb = 0x27008;
constexpr uint32_t kHaltCore = 0x33000, kHaltCore2x = 0x3300c;
constexpr uint32_t kVoteMahb = 1u << 6, kVoteSahb = 1u << 7, kVoteCore = 1u << 8, kVoteCore2x = 1u << 9;
constexpr uint32_t kHaltSe[2] = {0x27140, 0x27610};
constexpr uint32_t kVoteSe[2] = {1u << 11, 1u << 15};
constexpr uint32_t kRcgSe[2] = {0x27148, 0x27618};
constexpr uint32_t kSeBase[2] = {0x984000, 0x994000};
constexpr uint32_t kSeSize = 0x4000;
// TLMM pinctrl@f000000: one 0x1000 block per GPIO (C123: the block base plus
// 0x100000, not the block base; reads at 0xf030000 reset the machine).
constexpr uint64_t kTlmm = 0xf100000;
constexpr uint32_t kTlmmSize = 0x50000;
constexpr uint32_t kPins[] = {4, 5, 8, 9, 6, 53, 66, 75};

constexpr uint8_t kAddress = 0x11, kBrtLsb = 0x04, kBrtMsb = 0x05;
constexpr uint32_t kMaxLevel = 2047;
// CoreBrightness works in this range. The top level stands for kMaxNits; the panel
// luminance has not been measured, so these set the slider's scale, not an absolute.
constexpr uint32_t kMinNits = 2, kMidNits = 140, kMaxNits = 500;
constexpr uint32_t kStepMs = 16, kPollUs = 10, kDeadlineMs = 25;

struct Window {
	IOMemoryMap *map;
	volatile uint32_t *va;
};

Window gGcc, gSe[2], gTlmm;

uint32_t rd(volatile uint32_t *base, uint32_t reg) { return base[reg / 4]; }
void wr(volatile uint32_t *base, uint32_t reg, uint32_t value)
{
	base[reg / 4] = value;
	__asm__ volatile("dsb sy" ::: "memory");
}
uint32_t ioRead(void *ctx, uint32_t reg) { return rd(static_cast<volatile uint32_t *>(ctx), reg); }
void ioWrite(void *ctx, uint32_t reg, uint32_t value) { wr(static_cast<volatile uint32_t *>(ctx), reg, value); }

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

// One transfer, driven by polling: the owner is a work-loop timer, so the caller never
// waits; 25 ms per step matches the reference deadline.
int runTransfer(GeniI2c *bus, int rc)
{
	if (rc) {
		return GeniFailed;
	}
	const unsigned polls = kDeadlineMs * 1000 / kPollUs;
	for (unsigned i = 0; i < polls; ++i) {
		const int result = geni_i2c_poll(bus);
		if (result != GeniPending) {
			return result;
		}
		IODelay(kPollUs);
	}
	geni_i2c_timeout(bus);
	for (unsigned i = 0; i < polls; ++i) {
		const int result = geni_i2c_poll(bus);
		if (result != GeniPending) {
			return result;
		}
		IODelay(kPollUs);
	}
	return GeniFailed;
}

bool readLevel(GeniI2c *bus, uint32_t *level)
{
	if (runTransfer(bus, geni_i2c_start_read(bus, kBrtLsb)) != GeniDone) {
		return false;
	}
	const uint8_t lsb = bus->data;
	if (runTransfer(bus, geni_i2c_start_read(bus, kBrtMsb)) != GeniDone) {
		return false;
	}
	*level = (static_cast<uint32_t>(bus->data) << 3) | (lsb & 7u);
	return true;
}

bool writeLevel(GeniI2c *bus, uint32_t level)
{
	if (runTransfer(bus, geni_i2c_start_write(bus, kBrtLsb, static_cast<uint8_t>(level & 7u))) != GeniDone) {
		return false;
	}
	return runTransfer(bus, geni_i2c_start_write(bus, kBrtMsb, static_cast<uint8_t>((level >> 3) & 0xffu))) == GeniDone;
}

// The RCG root is off after the boot loader in the reference state (C117 for SE13), so
// select TCXO (19.2 MHz) before the branch can run. M/N stay at 0 (divider mode).
void selectTcxo(unsigned index)
{
	volatile uint32_t *base = gGcc.va;
	const uint32_t cmd = kRcgSe[index];
	wr(base, cmd + 8, 0);
	wr(base, cmd + 12, 0);
	wr(base, cmd + 4, (rd(base, cmd + 4) & (1u << 20)) | (1u << 8));
	wr(base, cmd, 0x5);
}

// Mainline i2c-qcom-geni.c, 19.2 MHz table, fast mode 400 kHz: div 2, high 5, low 11,
// cycle 22; CLK_SEL 0, SER_CLK_EN with the divider in M_CLK_CFG bits 15:4.
void configureEngine(unsigned index)
{
	volatile uint32_t *se = gSe[index].va;
	wr(se, 0x7c, 0);
	wr(se, GENI_CLK_CFG, (2u << 4) | 1u);
	wr(se, GENI_SCL_COUNTERS, (5u << 20) | (11u << 10) | 22u);
}

} // namespace

class YudiBacklight : public IOService {
	OSDeclareDefaultStructors(YudiBacklight)
	IOWorkLoop *loop = nullptr;
	IOTimerEventSource *tick = nullptr;
	GeniI2c bus[2] = {};
	bool usable[2] = {};
	bool published = false;
	bool verbose = false;
	uint32_t level = 0, from = 0, to = 0;
	uint32_t target = 0;
	uint64_t fadeStart = 0, fadePeriod = 0;
	bool fading = false;
	uint32_t writes = 0, failures = 0;
	volatile uint64_t request = 0;   // bit 63 set while the work loop has not taken it

	bool applyLevel(uint32_t value)
	{
		bool ok = true;
		for (unsigned i = 0; i < 2; ++i) {
			if (!usable[i]) {
				continue;
			}
			if (!writeLevel(&bus[i], value)) {
				++failures;
				ok = false;
				IOLog("yudi-backlight: engine%u write level=%u failed err=%u irq=%08x\n",
				      i, value, bus[i].error, bus[i].error_status);
			} else {
				++writes;
			}
		}
		if (ok) {
			level = value;
			if (verbose) {
				IOLog("yudi-backlight: level=%u writes=%u failures=%u\n", level, writes, failures);
			}
		}
		return ok;
	}

	void beginFade(uint32_t goal, uint32_t milliseconds)
	{
		from = level;
		to = goal;
		fadeStart = mach_absolute_time();
		nanoseconds_to_absolutetime(static_cast<uint64_t>(milliseconds) * NSEC_PER_MSEC, &fadePeriod);
		fading = milliseconds != 0;
		if (!fading) {
			applyLevel(to);
		}
	}

	static void tickFired(OSObject *owner, IOTimerEventSource *sender)
	{
		YudiBacklight *self = static_cast<YudiBacklight *>(owner);
		if (!self) {
			return;
		}
		const uint64_t pending = __atomic_exchange_n(&self->request, 0ull, __ATOMIC_ACQUIRE);
		if (pending >> 63) {
			self->beginFade(static_cast<uint32_t>((pending >> 16) & 0xffff), static_cast<uint32_t>(pending & 0xffff));
		}
		if (self->fading) {
			const uint64_t elapsed = mach_absolute_time() - self->fadeStart;
			uint32_t next = self->to;
			if (elapsed < self->fadePeriod) {
				next = static_cast<uint32_t>(static_cast<int64_t>(self->from) +
				    (static_cast<int64_t>(self->to) - static_cast<int64_t>(self->from)) *
				    static_cast<int64_t>(elapsed) / static_cast<int64_t>(self->fadePeriod));
			}
			if (next != self->level) {
				self->applyLevel(next);
			}
			if (next != self->to) {
				sender->setTimeoutMS(kStepMs);
				return;
			}
			self->fading = false;
		}
		if (__atomic_load_n(&self->request, __ATOMIC_ACQUIRE)) {
			sender->setTimeoutUS(1);
		}
	}

	static inline const OSMetaClass *gAppleClass = nullptr;
	static inline bool gImpersonating = false;
	static const OSMetaClass *appleMetaClass(const OSMetaClassBase *) { return gAppleClass; }
	bool impersonate()
	{
		enum { kSlots = 320, kGetMetaClass = 7 };
		const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
		gAppleClass = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
		OSSafeReleaseNULL(name);
		if (!gAppleClass) {
			return false;
		}
		uintptr_t *copy = static_cast<uintptr_t *>(IOMalloc(kSlots * sizeof(uintptr_t)));
		if (!copy) {
			return false;
		}
		memcpy(copy, *reinterpret_cast<uintptr_t **>(this), kSlots * sizeof(uintptr_t));
		copy[kGetMetaClass] = reinterpret_cast<uintptr_t>(&appleMetaClass);
		__asm__ volatile("dmb ish" ::: "memory");
		*reinterpret_cast<uintptr_t **>(this) = copy;
		return true;
	}

	void publish(uint32_t value)
	{
		OSDictionary *brightness = OSDictionary::withCapacity(3);
		OSDictionary *milliNits = OSDictionary::withCapacity(3);
		OSDictionary *parameters = OSDictionary::withCapacity(2);
		OSNumber *min = OSNumber::withNumber(0ULL, 32), *max = OSNumber::withNumber(kMaxLevel, 32);
		OSNumber *current = OSNumber::withNumber(value, 32);
		OSNumber *minMilli = OSNumber::withNumber(kMinNits * 1000ULL, 32);
		OSNumber *maxMilli = OSNumber::withNumber(kMaxNits * 1000ULL, 32);
		OSNumber *currentMilli = OSNumber::withNumber(static_cast<uint64_t>(value) * kMaxNits * 1000 / kMaxLevel, 32);
		if (brightness && milliNits && parameters && min && max && current && minMilli && maxMilli && currentMilli) {
			brightness->setObject("min", min);
			brightness->setObject("max", max);
			brightness->setObject("value", current);
			milliNits->setObject("min", minMilli);
			milliNits->setObject("max", maxMilli);
			milliNits->setObject("value", currentMilli);
			parameters->setObject("brightness", brightness);
			parameters->setObject("BrightnessMilliNits", milliNits);
			setProperty("IODisplayParameters", parameters);
		}
		OSSafeReleaseNULL(min);
		OSSafeReleaseNULL(max);
		OSSafeReleaseNULL(current);
		OSSafeReleaseNULL(minMilli);
		OSSafeReleaseNULL(maxMilli);
		OSSafeReleaseNULL(currentMilli);
		OSSafeReleaseNULL(brightness);
		OSSafeReleaseNULL(milliNits);
		OSSafeReleaseNULL(parameters);
	}

	// iPadOS 17 reads the marketing table and the calibration values as well; both
	// describe the same range as BrightnessMilliNits (reference display.md).
	// Do not publish backlight-calibration-parameters: CoreBrightness' DisplayCreateWithID
	// null-checks the dictionary but then reads current-for-max-backlight,
	// current-for-mid-backlight and hardware-max-current-limit with CFNumberGetValue and
	// no further check (21H461 CoreBrightness, DisplayCreateWithID+0x5a8). A dictionary
	// without those hardware-current keys faults backboardd; an absent dictionary takes
	// the handled no-calibration path (C148).
	void publishCalibration()
	{
		const int32_t table[] = {static_cast<int32_t>(kMinNits << 16), static_cast<int32_t>(kMidNits << 16),
		                         static_cast<int32_t>(kMaxNits << 16)};
		if (OSData *marketing = OSData::withBytes(table, sizeof table)) {
			setProperty("backlight-marketing-table", marketing);
			marketing->release();
		}
		if (OSData *value = OSData::withBytes(&table[2], sizeof table[2])) {
			setProperty("LmaxProduct", value);
			value->release();
		}
		const struct {
			const char *key;
			uint32_t nits;
		} products[] = {{"LminProduct", kMinNits}, {"LmidProduct", kMidNits}};
		for (const auto &product : products) {
			if (OSNumber *value = OSNumber::withNumber(product.nits, 32)) {
				setProperty(product.key, value);
				value->release();
			}
		}
	}

	static uint32_t levelForNits(int32_t fixed)
	{
		if (fixed <= 0) {
			return 0;
		}
		const uint64_t scale = static_cast<uint64_t>(kMaxNits) << 16;
		const uint64_t scaled = (static_cast<uint64_t>(fixed) * kMaxLevel + scale / 2) / scale;
		return scaled < 1 ? 1 : scaled > kMaxLevel ? kMaxLevel : static_cast<uint32_t>(scaled);
	}

public:
	bool startBacklight()
	{
		loop = IOWorkLoop::workLoop();
		tick = IOTimerEventSource::timerEventSource(this, &YudiBacklight::tickFired);
		if (!loop || !tick || loop->addEventSource(tick)) {
			return false;
		}
		for (unsigned i = 0; i < 2; ++i) {
			const GeniIo io = {ioRead, ioWrite, const_cast<uint32_t *>(gSe[i].va)};
			uint32_t config = 0;
			const uint32_t fw = rd(gSe[i].va, GENI_FW_REVISION);
			const uint32_t clk = rd(gSe[i].va, GENI_CLK_CFG);
			const uint32_t scl = rd(gSe[i].va, GENI_SCL_COUNTERS);
			if (!(clk & 1u) || !scl) {
				selectTcxo(i);
			}
			uint32_t afterClk = rd(gSe[i].va, GENI_CLK_CFG);
			if (!(afterClk & 1u) || !rd(gSe[i].va, GENI_SCL_COUNTERS)) {
				configureEngine(i);
				afterClk = rd(gSe[i].va, GENI_CLK_CFG);
			}
			const int prepared = geni_i2c_prepare(&bus[i], &io, kAddress, &config);
			usable[i] = prepared == 0;
			IOLog("yudi-backlight: engine%u fw=%08x proto=%u clk=%08x scl=%08x cfg=%08x prep=%d\n",
			      i, fw, (fw >> 8) & 0xffu, clk, scl, config, prepared);
		}
		if (!usable[0] && !usable[1]) {
			IOLog("yudi-backlight: no usable engine\n");
			return false;
		}
		uint32_t shown = kMaxLevel / 2;
		bool readOk = false;
		for (unsigned i = 0; i < 2 && !readOk; ++i) {
			if (usable[i] && readLevel(&bus[i], &shown)) {
				readOk = true;
			}
		}
		IOLog("yudi-backlight: level read=%u ok=%u\n", shown, readOk ? 1 : 0);
		if (!readOk) {
			shown = kMaxLevel / 2;
		}
		level = to = target = shown;
		uint32_t control = 1;
		PE_parse_boot_argn("backlight-control", &control, sizeof control);
		const bool impersonated = control == 1 && impersonate();
		if (impersonated) {
			setProperty("NativeSandboxGrantProcess", "backboardd");
			setProperty("backlight-control", true);
		}
		publishCalibration();
		publish(level);
		registerService();
		published = true;
		IOLog("yudi-backlight: published impersonated=%u level=%u engines=%u%u\n",
		      impersonated ? 1 : 0, level, usable[0] ? 1 : 0, usable[1] ? 1 : 0);
		return true;
	}

	IOReturn setProperties(OSObject *properties) override
	{
		OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
		if (!dictionary) {
			return kIOReturnBadArgument;
		}
		uint32_t goal;
		uint64_t milliseconds = 0;
		if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
			goal = levelForNits(static_cast<int32_t>(nits->unsigned32BitValue()));
		} else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
			OSNumber *fadePeriod = OSDynamicCast(OSNumber, dictionary->getObject("FadePeriod"));
			const int32_t requested = static_cast<int32_t>(brightness->unsigned32BitValue());
			goal = requested < 0 ? 0 : static_cast<uint32_t>(requested) > kMaxLevel ? kMaxLevel : static_cast<uint32_t>(requested);
			milliseconds = fadePeriod ? (static_cast<uint64_t>(fadePeriod->unsigned32BitValue()) * 1000) >> 16 : 0;
			if (milliseconds > 5000) {
				milliseconds = 5000;
			}
		} else {
			return kIOReturnSuccess;
		}
		IOLog("yudi-backlight: request level=%u fade=%llums\n", goal, milliseconds);
		__atomic_store_n(&request, (1ull << 63) | (static_cast<uint64_t>(goal) << 16) | milliseconds, __ATOMIC_RELEASE);
		publish(goal);
		tick->setTimeoutUS(1);
		return kIOReturnSuccess;
	}
};

OSDefineMetaClassAndStructors(YudiBacklight, IOService)

// Called by YudiDisplayProbe after the display provider started (backlight=1).
extern "C" void yudi_backlight_start(void)
{
	uint32_t enabled = 0;
	if (!PE_parse_boot_argn("backlight", &enabled, sizeof enabled) || enabled != 1) {
		return;
	}
	if (!mapWindow(gGcc, kGcc, kGccSize) || !mapWindow(gSe[0], kSeBase[0], kSeSize) ||
	    !mapWindow(gSe[1], kSeBase[1], kSeSize)) {
		IOLog("yudi-backlight: map failed gcc=%d se1=%d se5=%d\n", gGcc.va ? 1 : 0, gSe[0].va ? 1 : 0, gSe[1].va ? 1 : 0);
		return;
	}
	// Report the pads the stock dtbo assigns to the two chips; nothing is driven.
	if (mapWindow(gTlmm, kTlmm, kTlmmSize)) {
		for (unsigned i = 0; i < sizeof(kPins) / sizeof(kPins[0]); ++i) {
			const uint32_t ctl = rd(gTlmm.va, kPins[i] * 0x1000);
			IOLog("yudi-backlight: gpio%u ctl=%08x\n", kPins[i], ctl);
		}
	} else {
		IOLog("yudi-backlight: tlmm map failed\n");
	}
	wr(gGcc.va, kGccGpll0, rd(gGcc.va, kGccGpll0) | 1u);
	for (unsigned i = 0; i < 10000 && !(rd(gGcc.va, kGccGpll0Mode) & (1u << 31)); ++i) {
		IODelay(10);
	}
	wr(gGcc.va, kGccVote, rd(gGcc.va, kGccVote) | kVoteMahb | kVoteSahb | kVoteCore | kVoteCore2x | kVoteSe[0] | kVoteSe[1]);
	IOLog("yudi-backlight: gpll0=%08x vote=%08x mahb=%08x sahb=%08x core=%08x core2x=%08x se1=%08x se5=%08x\n",
	      rd(gGcc.va, kGccGpll0Mode), rd(gGcc.va, kGccVote), rd(gGcc.va, kHaltMahb),
	      rd(gGcc.va, kHaltSahb), rd(gGcc.va, kHaltCore), rd(gGcc.va, kHaltCore2x),
	      rd(gGcc.va, kHaltSe[0]), rd(gGcc.va, kHaltSe[1]));

	void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
	if (!handle) {
		IOLog("yudi-backlight: preModLoad failed\n");
		return;
	}
	yudi_backlight_static_init();
	const int metaStatus = OSMetaClass::postModLoad(handle);
	IOLog("yudi-backlight: meta=%d size=%u\n", metaStatus, static_cast<unsigned>(sizeof(YudiBacklight)));

	YudiBacklight *service = OSTypeAlloc(YudiBacklight);
	if (!service || !service->init() || !service->attach(IOService::getPlatform()) || !service->startBacklight()) {
		IOLog("yudi-backlight: start failed\n");
		if (service) {
			service->release();
		}
		return;
	}
	service->release();
}
