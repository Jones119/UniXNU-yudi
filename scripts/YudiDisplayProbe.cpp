// SPDX-License-Identifier: BSD-2-Clause-Patent
// yudi board probe for GopFramebuffer's Legacy display provider.
//
// drivers/GopFramebuffer/NativeLegacyDisplay.cpp is the owned subclass of the
// original IOMobileFramebufferLegacy: it overrides the slots this board
// implements and leaves every other slot to the original implementation the
// prelinked kernel carries (scripts/audit-yudi-legacy-display.py qualifies that
// image, scripts/build-gop-legacy-display.py binds the addresses).
//
// This translation unit is the board side of that contract:
//
//  * native_legacy_display_probe(), called by the xnu hook
//    offline-component-load-probes.patch after the prelinked
//    IOMobileGraphicsFamily is available (offline-legacy-register=1), runs the
//    class constructors and allocates/initializes the one owned instance;
//  * native_legacy_display_late_probe(), called by offline-legacy-start.patch
//    after IOKitBSDInit, loads IOSurface, builds an IOPlatformDevice over the
//    firmware framebuffer PE_current_console reports, and attaches/starts the
//    display on it;
//  * the native_legacy_* observers report what the backend did through IOLog,
//    which scripts/YudiBootLog.cpp mirrors to the userdata log window.
//
// The framebuffer is the firmware's: no panel timing, DPU pipe, GPU fence or
// vendor register is invented here. GPU presentation is a later step; until
// then every accepted swap is completed by the CPU copy path in the driver.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOService.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>

#include "YudiDisplayStartup.h"

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
// C76: the driver's own swap submission (blank frame), and the counters it keeps.
extern "C" bool native_legacy_self_swap(void *display);
extern "C" bool native_legacy_self_swap_surface(void *display, OSObject *surface);
extern "C" {extern volatile uint32_t native_legacy_swapstat[16];extern volatile uint64_t native_legacy_swap_timeouts;}
extern "C" volatile uint32_t native_legacy_ring_count;
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *),native_legacy_surface_allocation(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");
// 6.13.5: osfmk/kern/task.c's sampler (patches/xnu/yudi-bb-sample.patch).
extern "C" void yudi_bb_sample(void);
// 6.13.6: the crash-report exporter (scripts/YudiCrashLog.cpp).
extern "C" int yudi_crash_log_scan(void);
extern "C" void yudi_graphics_registry_snapshot(const char *phase);
// 6.14: the synthetic digitizer (scripts/YudiTouch.cpp) is published after the
// display has a userland client, so backboardd is already running when the HID
// device appears.
extern "C" void yudi_touch_probe(void);
// E4: the KTZ8866 backlight service (scripts/YudiBacklight.cpp).
extern "C" void yudi_backlight_start(void);
// E3: the Data persistence marker (scripts/YudiPersist.cpp).
extern "C" void yudi_persist_check(void);
// 7.3.5: the Novatek controller's GENI SPI bus (scripts/YudiSpi.cpp, C113).
extern "C" void yudi_spi_probe(void);
// Optional GPUCC diagnostic archive supplies a strong override. The weak stub
// keeps the default kernel link unchanged without an unresolved Mach-O import.
extern "C" __attribute__((weak)) kern_return_t yudi_gpu_diag_probe(void)
{
	return KERN_NOT_SUPPORTED;
}
extern "C" __attribute__((weak)) kern_return_t yudi_cmddb_probe(void)
{
	return KERN_NOT_SUPPORTED;
}
extern "C" __attribute__((weak)) kern_return_t yudi_gpupwr_probe(void)
{
	return KERN_NOT_SUPPORTED;
}
extern "C" __attribute__((weak)) kern_return_t yudi_gpuclk_probe(void)
{
	return KERN_NOT_SUPPORTED;
}
extern "C" kern_return_t yudi_keyboard_probe(void);
// Start periodic persistence before the SPI/crash threads and before
// load_init_program, so a stall in Data volume preparation cannot leave the
// previous boot's log header as the only record.
extern "C" void yudi_log_start(void);
// osfmk/console/serial_general.c: returns the previous console index; yudi has
// no serial port, so serial_console_enabled stays false and the call is a no-op.
extern "C" int switch_to_serial_console(void);
// osfmk/console/serial_console.c: the gate every console write passes
// (_cnputs), a plain writable int. Closing it stops the video console drawing
// while kprintf still fills the message ring YudiBootLog mirrors.
extern "C" int disableConsoleOutput;

namespace {

volatile uint32_t displayStage;
volatile uint32_t displayObjectSize;
volatile uint32_t displayParentMatch;
volatile uint32_t displayInitResult;
volatile uint32_t displayProbeMatch;
volatile uint32_t displayStartResult;
volatile uint32_t displayReleased;
volatile uint32_t displayTreeAttached;
volatile int32_t displayMetaStatus = -1;
volatile uint64_t displayObject;
volatile uint64_t displayNub;
volatile uint64_t videoBase;
volatile uint64_t videoVirtual;
volatile uint64_t videoBytes;
volatile uint32_t videoWidth;
volatile uint32_t videoHeight;
volatile uint32_t videoRowBytes;
volatile uint32_t gopWidth;
volatile uint32_t gopHeight;
volatile uint32_t gopMappings;
volatile uint32_t surfaceLoadStatus;
volatile uint32_t surfaceFound;
// The IOCoreSurfaceRoot service, borrowed for the surface-init test (C81).
volatile uint64_t surfaceRootService;
volatile uint32_t registrationCalls;
volatile uint32_t swapValidCalls;
volatile uint32_t swapAccepted;
volatile uint32_t swapRejected;
volatile uint32_t swapRejectReason;
volatile uint32_t swapStages[3];
volatile uint32_t transferCalls;
volatile int32_t transferStatus = -1;
volatile uint64_t transferBytes;
volatile uint32_t retirementCalls;
volatile uint32_t retiredGeneration;
volatile uint32_t presentedGeneration;
volatile uint32_t guardSlot;
volatile uint64_t guardCaller;
volatile uint32_t vsyncSent;
volatile uint32_t vsyncArms;
volatile uint32_t vsyncIdle;
volatile uint32_t vsyncLate;
volatile uint32_t vsyncStarts;
volatile uint32_t vsyncRefresh;
volatile uint32_t vsyncHz;
volatile uint32_t frameCount;
volatile uint32_t copyCalls;
volatile uint64_t copyBytes;
volatile uint64_t copyTicks;
volatile uint32_t pmCalls;
volatile uint32_t pmStage;
volatile int32_t pmStatus = -1;
volatile uint32_t clientCalls;
volatile int32_t clientPid;
volatile uint64_t clientTask;
// 6.14/C109: the synthetic digitizer is published only after the second IOMFB
// client, so backboardd (the first client) is already running and DriverKit
// has a host for its HID event service.
volatile uint32_t touchClientThread;
// Frame/copy cost sampling (C106): the compositor's frame rate and the per-swap
// copy cost as histograms, so the scanout copy can be sized against real data
// instead of the "143-285 ms per swap" note the driver carries.
static const uint32_t copyEdgesMs[9] = {1, 2, 4, 8, 16, 33, 66, 133, 266};
volatile uint32_t copyHist[10];
volatile uint64_t copyTicksMin = ~0ull;
volatile uint64_t copyTicksMax;
static const uint32_t frameEdgesMs[8] = {16, 33, 66, 133, 266, 500, 1000, 2000};
volatile uint32_t frameHist[9];
volatile uint64_t lastFrameTick;
volatile uint32_t perfThreadStarted;
// C105: the kernel video console owns the same scanout buffer the driver copies
// into, so its kprintf scrolling overdraws every presented frame. The first
// successful IOMobileFramebufferUserClient open means userland owns the display;
// the console then moves to the serial port for good (the message ring still
// reaches the persistent userdata log through YudiBootLog).
volatile uint32_t consoleReleased;
volatile uint32_t gpuFallbacks;
volatile int32_t gpuLastStatus;
volatile uint64_t startedDisplay;
volatile uint32_t gpuDiagThreadStarted;
volatile uint32_t cmdDbThreadStarted;
volatile uint32_t gpuPowerThreadStarted;
volatile uint32_t gpuClockThreadStarted;
volatile uint32_t crashLogThreadStarted;
volatile uint32_t surfaceWaitMs = yudi_display::kDefaultSurfaceWaitMs;
volatile uint32_t surfaceWaitAttempts;

IOService *pendingDisplay;

bool bootArgUnsigned(const char *name, unsigned *out)
{
	unsigned value = 0;
	if (!PE_parse_boot_argn(name, &value, sizeof value)) {
		return false;
	}
	*out = value;
	return true;
}

// Official display step 2.3: the CPU presentation path has to show a known
// picture. The bars go into the same scanout mapping the driver copies into
// (created with kIOMapInhibitCache, so the stores reach the display), and the
// console has to stop drawing first or its scroll would paint over them.
void drawTestPattern(const char *tag)
{
	if (!videoVirtual || !videoWidth || !videoHeight || videoRowBytes < videoWidth * 4 ||
	    (videoVirtual | videoRowBytes) & 3) {
		IOLog("yudi-display: test pattern unavailable v=%llx %ux%u%u\n",
		      videoVirtual, videoWidth, videoHeight, videoRowBytes);
		return;
	}
	static const uint32_t bars[8] = {
		0xffffffff, 0xff00ffff, 0xffffff00, 0xff00ff00,
		0xffff00ff, 0xffff0000, 0xff0000ff, 0xff000000
	};
	volatile uint32_t *fb = reinterpret_cast<volatile uint32_t *>(static_cast<uintptr_t>(videoVirtual));
	const uint32_t step = videoRowBytes / 4;
	for (uint32_t y = 0; y < videoHeight; ++y) {
		volatile uint32_t *row = fb + (uint64_t)y * step;
		for (uint32_t x = 0; x < videoWidth; ++x) {
			row[x] = bars[(uint64_t)x * 8 / videoWidth];
		}
	}
	__asm__ volatile("dsb oshst" ::: "memory");
	IOLog("yudi-display: test pattern %s %ux%u stride=%u bytes=%llu base=%llx first=%08x\n",
	      tag, videoWidth, videoHeight, videoRowBytes, videoBytes, videoVirtual, bars[0]);
}

// Deferred on purpose: the persistent window opens at ~58 s, so a switch or a
// copy that hangs here still leaves a session behind for the reader.
static void yudi_pattern_thread(void *, wait_result_t)
{
	IOSleep(45000);
	IOLog("yudi-display: serial console switch=%d\n", switch_to_serial_console());
	drawTestPattern("cpu-scanout");
}

// Official display step 5: read the refresh timing the firmware left running.
// SM8475's MDSS is at 0xae00000 (stock single.dtb: mdss_mdp@ae00000 +0x84000,
// dsi_ctrl0's mdp_intf_base 0xae36000), the same register block the reference
// DisplayTimingProbe.cpp samples on SM8550. The block is still powered because
// the firmware's GOP scanout is what the screen shows. Read-only.
static void yudiDpuSample(volatile uint32_t *mdp)
{
	auto rd = [&](uint32_t off) { return mdp[off / 4]; };
	const uint32_t intf[2] = {0x35000, 0x36000};
	const uint32_t ver0 = rd(0x0000), ver1 = rd(0x1000);
	uint32_t en[2], cfg[2], cnt[2], fc0[2], ln0[2], vsp[2], st[2];
	for (unsigned i = 0; i < 2; ++i) {
		en[i] = rd(intf[i] + 0x06c);
		cfg[i] = rd(intf[i] + 0x004);
		cnt[i] = rd(intf[i] + 0x0a8);
		fc0[i] = rd(intf[i] + 0x0ac);
		ln0[i] = rd(intf[i] + 0x0b0);
		vsp[i] = rd(intf[i] + 0x00c);
		st[i] = rd(intf[i] + 0x26c);
	}
	const uint64_t began = mach_absolute_time();
	IOSleep(1000);
	uint32_t fc1[2], ln1[2];
	for (unsigned i = 0; i < 2; ++i) {
		fc1[i] = rd(intf[i] + 0x0ac);
		ln1[i] = rd(intf[i] + 0x0b0);
	}
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time() - began, &ns);
	auto fps = [&](unsigned i, uint32_t *whole, uint32_t *milli) {
		const uint32_t delta = fc1[i] - fc0[i];
		const uint64_t m = ns ? (uint64_t)delta * 1000000000000ULL / ns : 0;
		*whole = (uint32_t)(m / 1000);
		*milli = (uint32_t)(m % 1000);
	};
	uint32_t fps0 = 0, fps0m = 0, fps1 = 0, fps1m = 0;
	fps(0, &fps0, &fps0m);
	fps(1, &fps1, &fps1m);
	IOLog("yudi-dpu: ver=%08x/%08x elapsed=%lluns\n", ver0, ver1, (unsigned long long)ns);
	IOLog("yudi-dpu: intf0 en=%u cfg=%08x cnt=%u fc=%u->%u(%u.%03uHz) ln=%u->%u vsp=%u st=%08x\n",
	      en[0], cfg[0], cnt[0], fc0[0], fc1[0], fps0, fps0m, ln0[0], ln1[0], vsp[0], st[0]);
	IOLog("yudi-dpu: intf1 en=%u cfg=%08x cnt=%u fc=%u->%u(%u.%03uHz) ln=%u->%u vsp=%u st=%08x\n",
	      en[1], cfg[1], cnt[1], fc0[1], fc1[1], fps1, fps1m, ln0[1], ln1[1], vsp[1], st[1]);
	PE_Video video = {};
	const uint32_t gop = PE_current_console(&video) ? 0 : (uint32_t)video.v_baseAddr;
	IOLog("yudi-dpu: vig0 src=%08x stride=%08x fmt=%08x gop=%08x ctl0=%08x/%08x ctl1=%08x/%08x\n",
	      rd(0x4014), rd(0x4024), rd(0x4030), gop, rd(0x15018), rd(0x150f4), rd(0x16018), rd(0x160f4));
}

static void yudi_dpu_thread(void *, wait_result_t)
{
	IOSleep(60000);
	IODeviceMemory *memory = IODeviceMemory::withRange(0xae00000, 0x84000);
	IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
	if (memory) {
		memory->release();
	}
	if (!map || !map->getVirtualAddress()) {
		IOLog("yudi-dpu: map failed\n");
		if (map) {
			map->release();
		}
		return;
	}
	yudiDpuSample(reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()));
	map->release();
}

// C78: identify the surface factory from the root service's vtable. This runs from the
// swap thread, after the persistent log window opens; the late probe must not do it
// (a fault there leaves no record).
static void yudiSurfaceDump(void)
{
	unsigned enabled = 0;
	if (!bootArgUnsigned("yudi-surface-dump", &enabled) || !enabled) {
		return;
	}
	OSDictionary *matching = IOService::nameMatching("IOCoreSurfaceRoot");
	IOService *service = matching ? IOService::waitForMatchingService(matching, 0) : nullptr;
	OSSafeReleaseNULL(matching);
	if (!service) {
		IOLog("yudi-surface: root missing\n");
		return;
	}
	const uint64_t vptr = *reinterpret_cast<const uint64_t *>(service);
	IOLog("yudi-surface: root=%llx vptr=%llx\n", (unsigned long long)(uintptr_t)service,
	      (unsigned long long)vptr);
	if (vptr < 0xfffffff004000000ULL || vptr >= 0xfffffff007600000ULL) {
		IOLog("yudi-surface: vptr outside the prelinked image, skipped\n");
		OSSafeReleaseNULL(service);
		return;
	}
	const volatile uint64_t *table = reinterpret_cast<const volatile uint64_t *>(static_cast<uintptr_t>(vptr));
	for (unsigned base = 0; base < 96; base += 8) {
		IOLog("yudi-surface: vtable %u: %llx %llx %llx %llx %llx %llx %llx %llx\n", base,
		      table[base], table[base + 1], table[base + 2], table[base + 3],
		      table[base + 4], table[base + 5], table[base + 6], table[base + 7]);
	}
	OSSafeReleaseNULL(service);
}

// C80: take the IOSurface class from the metaclass registry and allocate one instance.
// This only proves the class is reachable and its allocator is callable; initialising it
// by properties is the next step once the allocation is observed. Boot-arg yudi-surface=1.
static void yudiSurfaceAlloc(void)
{
	unsigned enabled = 0;
	if (!bootArgUnsigned("yudi-surface", &enabled) || !enabled) {
		return;
	}
	// The symbol is interned; a one-shot test leaves it behind rather than guess at
	// release constness here.
	const OSSymbol *name = OSSymbol::withCString("IOSurface");
	const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
	if (!meta) {
		IOLog("yudi-surface: class not found\n");
		return;
	}
	IOLog("yudi-surface: class=%s size=%u meta=%llx\n", meta->getClassName(), meta->getClassSize(),
	      (unsigned long long)(uintptr_t)meta);
	OSObject *object = meta->alloc();
	if (!object) {
		IOLog("yudi-surface: alloc failed\n");
		return;
	}
	IOLog("yudi-surface: object=%llx width=%llu height=%llu stride=%llu allocation=%llu format=%u planes=%u\n",
	      (unsigned long long)(uintptr_t)object,
	      native_legacy_surface_width(object), native_legacy_surface_height(object),
	      native_legacy_surface_stride(object), native_legacy_surface_allocation(object),
	      native_legacy_surface_format(object), native_legacy_surface_planes(object));
}

// C81: the properties IOSurface::init reads (keys located statically in the kext).
static OSDictionary *yudiSurfaceProperties(void)
{
	OSDictionary *dict = OSDictionary::withCapacity(8);
	if (!dict) {
		return nullptr;
	}
	static const struct {
		const char *key;
		uint64_t value;
	} items[] = {
		{"IOSurfaceWidth", 2880},
		{"IOSurfaceHeight", 1800},
		{"IOSurfaceBytesPerRow", 11520},
		{"IOSurfacePixelFormat", 0x42475241},  // 'BGRA'
		{"IOSurfaceAllocSize", 2880ull * 1800 * 4},
	};
	for (const auto &item : items) {
		OSNumber *number = OSNumber::withNumber(item.value, 32);
		if (number) {
			dict->setObject(item.key, number);
			number->release();
		}
	}
	return dict;
}

// C82: allocate one IOSurface and run the class's own init (0xfffffff004b99720, the only
// function that reads the IOSurfaceWidth family of keys) with the root service, then submit it
// through the family's queue. This is the regular path now: no boot-arg gates it.
static void yudiSurfaceInit(void)
{
	if (!surfaceRootService || !startedDisplay) {
		return;
	}
	const OSSymbol *name = OSSymbol::withCString("IOSurface");
	const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
	if (!meta) {
		IOLog("yudi-surface: class not found\n");
		return;
	}
	OSObject *object = meta->alloc();
	if (!object) {
		IOLog("yudi-surface: alloc failed\n");
		return;
	}
	const uint64_t vptr = *reinterpret_cast<const uint64_t *>(object);
	IOLog("yudi-surface: object=%llx vptr=%llx\n", (unsigned long long)(uintptr_t)object,
	      (unsigned long long)vptr);
	if ((vptr & 0xfffffffffffff000ULL) != 0xfffffff005d3a000ULL ||
	    vptr - 0xfffffff005d3a808ULL > 0x40000000ULL) {
		IOLog("yudi-surface: vtable not the image one, init skipped\n");
		return;
	}
	const uint64_t slide = vptr - 0xfffffff005d3a808ULL;
	OSDictionary *dict = yudiSurfaceProperties();
	bool ok = false;
	if (dict && surfaceRootService) {
		typedef bool (*InitFn)(OSObject *, void *, uint64_t, OSDictionary *, uint64_t);
		InitFn init = (InitFn)(0xfffffff004b99720ULL + slide);
		IOLog("yudi-surface: init=%llx root=%llx dict=%llx\n", (unsigned long long)(uintptr_t)init,
		      (unsigned long long)surfaceRootService, (unsigned long long)(uintptr_t)dict);
		ok = init(object, (void *)(uintptr_t)surfaceRootService, 0, dict, 0);
	}
	IOLog("yudi-surface: init=%u w=%llu h=%llu stride=%llu allocation=%llu format=%u planes=%u\n",
	      (unsigned)ok, native_legacy_surface_width(object), native_legacy_surface_height(object),
	      native_legacy_surface_stride(object), native_legacy_surface_allocation(object),
	      native_legacy_surface_format(object), native_legacy_surface_planes(object));
	if (ok && startedDisplay) {
		IOMemoryDescriptor *memory = native_legacy_surface_descriptor(object);
		// C82: the surface's descriptor is created unwired; the family's retirement completes it, so
		// wire it here or that complete() asserts (_wireCount == 0).
		const IOReturn wire = memory ? memory->prepare(kIODirectionOut) : kIOReturnError;
		IOLog("yudi-surface: wire=%d\n", (int)wire);
		const bool submitted = native_legacy_self_swap_surface(
		    reinterpret_cast<void *>(static_cast<uintptr_t>(startedDisplay)), object);
		IOLog("yudi-surface: swap submitted=%u stats validated=%u copies=%u flips=%u retired=%u\n",
		      (unsigned)submitted, native_legacy_swapstat[0], native_legacy_swapstat[7],
		      native_legacy_swapstat[9], native_legacy_swapstat[11]);
	}
}

// C88/6.13.5: a client that never opens the display can be "not matched" or
// "never tried"; only the registry can tell them apart. Asks which names this
// service answers to and how many services each name matches. Runs from the
// swap thread, after the persistent log window opens; off unless yudi-mfb-match=1.
static void yudiDisplayMatchProbe(void)
{
	unsigned enabled = 0;
	if (!bootArgUnsigned("yudi-mfb-match", &enabled) || !enabled) {
		return;
	}
	IOService *display = reinterpret_cast<IOService *>(static_cast<uintptr_t>(startedDisplay));
	if (!display) {
		IOLog("yudi-match: no display object\n");
		return;
	}
	const OSMetaClass *meta = display->getMetaClass();
	IOLog("yudi-match: class=%s iomfb=%d legacy=%d service=%d apple=%d\n",
	      meta ? meta->getClassName() : "-",
	      display->metaCast("IOMobileFramebuffer") != nullptr,
	      display->metaCast("IOMobileFramebufferLegacy") != nullptr,
	      display->metaCast("IOMobileFramebufferService") != nullptr,
	      display->metaCast("AppleMobileFramebuffer") != nullptr);
	const char *names[3] = { "IOMobileFramebuffer", "IOMobileFramebufferService", "AppleMobileFramebuffer" };
	for (unsigned index = 0; index < 3; ++index) {
		OSDictionary *matching = IOService::serviceMatching(names[index]);
		if (!matching) {
			IOLog("yudi-match: %s => dict failed\n", names[index]);
			continue;
		}
		unsigned count = 0;
		OSIterator *iterator = IOService::getMatchingServices(matching);
		matching->release();
		if (iterator) {
			while (iterator->getNextObject()) {
				++count;
			}
		}
		IOLog("yudi-match: %s => %u\n", names[index], count);
	}
}

// C76: one swap the compositor never submits (SpringBoard still traps). The
// driver hands a blank request to the unchanged family's queue; this thread
// only waits until the display has started, asks for the swap and reads the
// driver's counters back. Off unless yudi-swap=1.
static void yudi_swap_thread(void *, wait_result_t)
{
	unsigned delay = 20;
	bootArgUnsigned("yudi-swap-delay", &delay);
	IOSleep((uint32_t)delay * 1000);
	yudiDisplayMatchProbe();
	yudiSurfaceDump();
	yudiSurfaceAlloc();
	yudiSurfaceInit();
	const bool submitted = native_legacy_self_swap(reinterpret_cast<void *>(static_cast<uintptr_t>(startedDisplay)));
	IOSleep(2000);
	IOLog("yudi-swap: submitted=%u validated=%u kicks=%u copies=%u blank=%u flips=%u retired=%u timeouts=%llu events=%u\n",
	      submitted, native_legacy_swapstat[0], native_legacy_swapstat[1], native_legacy_swapstat[7], native_legacy_swapstat[8],
	      native_legacy_swapstat[9], native_legacy_swapstat[11], native_legacy_swap_timeouts, native_legacy_ring_count);
	IOLog("yudi-swap: frames=%u copies=%u bytes=%llu\n", frameCount, copyCalls, copyBytes);
}

// 6.13.5.5: backboardd is fully idle by 210 s, so sample it from 100 s on,
// once a second, and let the kernel side print only when the pc set changes.
// The delay runs from this thread's start (the display starts at ~40 s).
static void yudi_bb_thread(void *, wait_result_t)
{
	unsigned delay = 60;
	unsigned rounds = 100;
	bootArgUnsigned("yudi-bb-sample-delay", &delay);
	bootArgUnsigned("yudi-bb-sample-rounds", &rounds);
	IOSleep((uint32_t)delay * 1000);
	IOLog("yudi-bb: sampling delay=%u rounds=%u interval=1s\n", delay, rounds);
	for (unsigned round = 1; round <= rounds; ++round) {
		yudi_bb_sample();
		IOSleep(1000);
	}
	IOLog("yudi-bb: sampling done rounds=%u\n", rounds);
}

// 6.13.6: SpringBoard's crash reports live on the Data volume; the display
// probe owns the boot timeline, so it also owns this export. Three rounds
// cover a report ReportCrash writes after the first scan.
static void yudi_crash_thread(void *, wait_result_t)
{
	unsigned delay = 200, rounds = 5, gap = 30;
	bootArgUnsigned("yudi-crash-log-delay", &delay);
	bootArgUnsigned("yudi-crash-log-rounds", &rounds);
	bootArgUnsigned("yudi-crash-log-gap", &gap);
	// Capture the early provider state before the long report delay. The
	// surface install/CADisplay failure window is otherwise missed.
	yudi_graphics_registry_snapshot("early");
	IOSleep((uint32_t)delay * 1000);
	IOLog("yudi-crash: sampling delay=%u rounds=%u gap=%u\n", delay, rounds, gap);
	yudi_graphics_registry_snapshot("start");
	// The report scanner intentionally starts even when display publication
	// fails. SpringBoard and contextstored can then be diagnosed from Data.
	for (unsigned round = 1; round <= rounds; ++round) {
		IOLog("yudi-crash: round=%u scan=%d\n", round, yudi_crash_log_scan());
		IOSleep((uint32_t)gap * 1000);
	}
	yudi_graphics_registry_snapshot("end");
	IOLog("yudi-crash: sampling done rounds=%u\n", rounds);
}

static void yudiCrashLogStart(void)
{
	unsigned enabled = 0;
	if (!bootArgUnsigned("yudi-crash-log", &enabled) || !enabled) {
		return;
	}
	yudi_log_start();
	yudi_display::start_once(crashLogThreadStarted, []() {
		thread_t thread = THREAD_NULL;
		const kern_return_t result = kernel_thread_start(yudi_crash_thread, nullptr, &thread);
		IOLog("yudi-display: crash thread start=0x%x\n", result);
		if (result == KERN_SUCCESS) {
			thread_deallocate(thread);
			return true;
		}
		return false;
	});
}

// 6.14: Phase 1 of the touch port. The delay lets launchd/backboardd settle;
// the probe itself is gated by yudi-touch=1 inside YudiTouch.cpp.
static void yudi_touch_thread(void *, wait_result_t)
{
	unsigned delay = 20;
	bootArgUnsigned("yudi-touch-delay", &delay);
	IOSleep((uint32_t)delay * 1000);
	yudi_touch_probe();
}

// E3: the Data marker runs after launchd mounted /private/var (about 163 s).
static void yudi_persist_thread(void *, wait_result_t)
{
	unsigned delay = 60;
	bootArgUnsigned("yudi-persist-delay", &delay);
	IOSleep((uint32_t)delay * 1000);
	yudi_persist_check();
}

// E4: publish the backlight after the display provider starts, before backboardd
// brings up CoreBrightness and looks for the service.
static void yudi_backlight_thread(void *, wait_result_t)
{
	unsigned delay = 5;
	bootArgUnsigned("backlight-delay", &delay);
	IOSleep((uint32_t)delay * 1000);
	yudi_backlight_start();
}

// 7.3.5: Phase 2, the real bus. It runs after the display has started, since the
// probe owns the boot timeline; yudi-spi=<1|2|3> picks how far it goes.
static void yudi_spi_thread(void *, wait_result_t)
{
	unsigned delay = 25;
	bootArgUnsigned("yudi-spi-delay", &delay);
	IOSleep((uint32_t)delay * 1000);
	yudi_spi_probe();
}

// M3 preflight: yudi-gmu=1 is consumed by the optional GPUCC archive. Start
// this before display publication so a display-only failure cannot hide it.
// The weak default definition returns immediately and touches no hardware.
static void yudi_gpu_diag_thread(void *, wait_result_t)
{
	const kern_return_t result = yudi_gpu_diag_probe();
	IOLog("yudi-gmu: probe rc=0x%x\n", result);
}

static void yudiGpuDiagStart(void)
{
	unsigned stage = 0;
	if (!bootArgUnsigned("yudi-gmu", &stage) || !stage || gpuDiagThreadStarted) {
		return;
	}
	gpuDiagThreadStarted = 1;
	yudi_log_start();
	thread_t thread = THREAD_NULL;
	const kern_return_t result = kernel_thread_start(yudi_gpu_diag_thread, nullptr, &thread);
	IOLog("yudi-gmu: thread start=0x%x stage=%u\n", result, stage);
	if (result == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		gpuDiagThreadStarted = 0;
	}
}

static void yudi_cmddb_thread(void *, wait_result_t)
{
	const kern_return_t result = yudi_cmddb_probe();
	IOLog("yudi-cmddb: probe rc=0x%x\n", result);
}

static void yudiCmdDbStart(void)
{
	unsigned stage = 0;
	if (!bootArgUnsigned("yudi-cmddb", &stage) || !stage || cmdDbThreadStarted) {
		return;
	}
	cmdDbThreadStarted = 1;
	yudi_log_start();
	thread_t thread = THREAD_NULL;
	const kern_return_t result = kernel_thread_start(yudi_cmddb_thread, nullptr, &thread);
	IOLog("yudi-cmddb: thread start=0x%x stage=%u\n", result, stage);
	if (result == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		cmdDbThreadStarted = 0;
	}
}

static void yudi_gpu_power_thread(void *, wait_result_t)
{
	const kern_return_t result = yudi_gpupwr_probe();
	IOLog("yudi-gpupwr: probe rc=0x%x\n", result);
}

static void yudiGpuPowerStart(void)
{
	unsigned stage = 0;
	if (!bootArgUnsigned("yudi-gpupwr", &stage) || !stage || gpuPowerThreadStarted) {
		return;
	}
	gpuPowerThreadStarted = 1;
	yudi_log_start();
	thread_t thread = THREAD_NULL;
	const kern_return_t result = kernel_thread_start(yudi_gpu_power_thread, nullptr, &thread);
	IOLog("yudi-gpupwr: thread start=0x%x stage=%u\n", result, stage);
	if (result == KERN_SUCCESS) {
		thread_deallocate(thread);
	} else {
		gpuPowerThreadStarted = 0;
	}
}

static void yudi_gpu_clock_thread(void *, wait_result_t)
{
	const kern_return_t result = yudi_gpuclk_probe();
	IOLog("yudi-gpuclk: probe rc=0x%x\n", result);
}

static void yudiGpuClockStart(void)
{
	unsigned stage = 0;
	if (!bootArgUnsigned("yudi-gpuclk", &stage) || !stage || gpuClockThreadStarted)
		return;
	gpuClockThreadStarted = 1;
	yudi_log_start();
	thread_t thread = THREAD_NULL;
	const kern_return_t result = kernel_thread_start(yudi_gpu_clock_thread, nullptr, &thread);
	IOLog("yudi-gpuclk: thread start=0x%x stage=%u\n", result, stage);
	if (result == KERN_SUCCESS) thread_deallocate(thread);
	else gpuClockThreadStarted = 0;
}


}  // namespace

// The observer contract of NativeLegacyDisplay.cpp. Every entry is called from
// the owned backend; each one records the fact and leaves the verdict alone.
extern "C" void native_legacy_registration_observed(IOService *)
{
	++registrationCalls;
	IOLog("yudi-display: registered (%u)\n", registrationCalls);
}

extern "C" bool native_legacy_gop_mapping_observed(IOService *object, IOMemoryMap *mapping, uint32_t width, uint32_t height)
{
	if ((uintptr_t)object != displayObject) {
		panic("NativeLegacyDisplay: wrong mapping owner");
	}
	++gopMappings;
	gopWidth = width;
	gopHeight = height;
	if (mapping) {
		videoBase = mapping->getPhysicalAddress();
		videoVirtual = (uintptr_t)mapping->getVirtualAddress();
		videoBytes = mapping->getLength();
	}
	IOLog("yudi-display: gop %ux%u base=%llx bytes=%llu map=%u\n", width, height, videoBase, videoBytes, gopMappings);
	return true;
}

extern "C" bool native_legacy_prepare_scanout(void)
{
	// The firmware console may keep drawing until the display starts, and the
	// driver copies each frame in one pass; nothing to coordinate with here.
	return true;
}

extern "C" void native_legacy_swap_stage(unsigned stage)
{
	if (stage < 3) {
		++swapStages[stage];
	}
}

extern "C" void native_legacy_swap_validation_observed(bool accepted, unsigned reason, const void *, const void *)
{
	++swapValidCalls;
	if (accepted) {
		++swapAccepted;
	} else {
		++swapRejected;
		swapRejectReason = reason;
		if (swapRejected <= 4) {
			IOLog("yudi-display: swap refused reason=%u (accepted=%u refused=%u)\n",
			      reason, swapAccepted, swapRejected);
		}
	}
}

extern "C" void native_legacy_transfer_observed(IOReturn status, const void *, uint64_t bytes)
{
	++transferCalls;
	transferStatus = status;
	transferBytes = bytes;
	if (status != kIOReturnSuccess && transferCalls <= 4) {
		IOLog("yudi-display: copy failed status=%08x bytes=%llu\n", (unsigned)status, bytes);
	}
}

static uint64_t ticksToMs(uint64_t ticks)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(ticks, &ns);
	return ns / 1000000;
}

extern "C" void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes)
{
	++copyCalls;
	copyTicks += ticks;
	copyBytes += bytes;
	const uint64_t ms = ticksToMs(ticks);
	if (ms < copyTicksMin) {
		copyTicksMin = ms;
	}
	if (ms > copyTicksMax) {
		copyTicksMax = ms;
	}
	unsigned bucket = 0;
	while (bucket < 9 && ms >= copyEdgesMs[bucket]) {
		++bucket;
	}
	++copyHist[bucket];
}

static void yudi_perf_print(void)
{
	const uint64_t mean = copyCalls ? ticksToMs(copyTicks) / copyCalls : 0;
	IOLog("yudi-perf: frames=%u copy=%u bytes=%llu avgms=%llu minms=%llu maxms=%llu presented=%u retired=%u\n",
	      frameCount, copyCalls, copyBytes, mean,
	      copyTicksMin == ~0ull ? 0 : copyTicksMin, copyTicksMax, presentedGeneration, retiredGeneration);
	IOLog("yudi-perf: copyhist <1/2/4/8/16/33/66/133/266/266+ = %u/%u/%u/%u/%u/%u/%u/%u/%u/%u\n",
	      copyHist[0], copyHist[1], copyHist[2], copyHist[3], copyHist[4],
	      copyHist[5], copyHist[6], copyHist[7], copyHist[8], copyHist[9]);
	IOLog("yudi-perf: framegap <16/33/66/133/266/500/1000/2000/2000+ = %u/%u/%u/%u/%u/%u/%u/%u/%u\n",
	      frameHist[0], frameHist[1], frameHist[2], frameHist[3], frameHist[4],
	      frameHist[5], frameHist[6], frameHist[7], frameHist[8]);
	IOLog("yudi-perf: vsync sent=%u arms=%u idle=%u late=%u timeouts=%llu gpu=%u swapstat=%u,%u,%u,%u,%u,%u,%u,%u,%u\n",
	      vsyncSent, vsyncArms, vsyncIdle, vsyncLate, native_legacy_swap_timeouts, gpuFallbacks,
	      native_legacy_swapstat[0], native_legacy_swapstat[1], native_legacy_swapstat[2],
	      native_legacy_swapstat[3], native_legacy_swapstat[4], native_legacy_swapstat[5],
	      native_legacy_swapstat[6], native_legacy_swapstat[7], native_legacy_swapstat[8]);
}

static void yudi_perf_thread(void *, wait_result_t)
{
	for (;;) {
		IOSleep(30000);
		yudi_perf_print();
	}
}

extern "C" void native_legacy_retirement_observed(IOService *display)
{
	++retirementCalls;
	if (display) {
		const unsigned char *bytes = reinterpret_cast<const unsigned char *>(display);
		uint32_t completed = 0, presented = 0;
		memcpy(&completed, bytes + 5820, 4);
		memcpy(&presented, bytes + 5824, 4);
		retiredGeneration = completed;
		presentedGeneration = presented;
	}
}

extern "C" void native_legacy_client_enter(task_t task, uint32_t)
{
	++clientCalls;
	clientTask = (uintptr_t)task;
	clientPid = task ? proc_pid((proc_t)get_bsdtask_info(task)) : 0;
}

// Deferred out of the client's open path: the console switch takes the video
// console's own locks, so it runs on a kernel thread a moment later. The first
// frame is minutes away, so a short delay costs nothing.
static void yudi_console_release_thread(void *, wait_result_t)
{
	IOSleep(2000);
	const int previous = switch_to_serial_console();
	/* The serial switch is a no-op without a serial port. Close the console
	 * output gate instead: every video write passes it, so the text console
	 * stops scrolling over presented frames while the message ring keeps
	 * filling for the persistent log. */
	disableConsoleOutput = TRUE;
	/* Erase the text image this console already painted, so the next frame
	 * the driver copies is the only content on the scanout. */
	if (videoVirtual && videoRowBytes && videoHeight) {
		volatile unsigned char *row = reinterpret_cast<volatile unsigned char *>(static_cast<uintptr_t>(videoVirtual));
		for (uint32_t y = 0; y < videoHeight; ++y) {
			for (uint32_t x = 0; x < videoRowBytes; ++x) {
				row[x] = 0;
			}
			row += videoRowBytes;
		}
		__asm__ volatile("dsb oshst" ::: "memory");
	}
	IOLog("yudi-display: console muted previous=%d bytes=%llu\n", previous, videoBytes);
}

extern "C" void native_legacy_client_observed(IOReturn status, IOUserClient *client)
{
	IOLog("yudi-display: client %s pid=%d status=%08x\n",
	      client ? client->getMetaClass()->getClassName() : "none", clientPid, (unsigned)status);
	if (status == kIOReturnSuccess && !consoleReleased) {
		consoleReleased = 1;
		thread_t thread = nullptr;
		const kern_return_t result = kernel_thread_start(yudi_console_release_thread, nullptr, &thread);
		IOLog("yudi-display: console release start=0x%x\n", result);
		if (result == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
	unsigned touch = 0;
	if (clientCalls >= 2 && !touchClientThread && bootArgUnsigned("yudi-touch", &touch) && touch) {
		touchClientThread = 1;
		thread_t thread = THREAD_NULL;
		const kern_return_t result = kernel_thread_start(yudi_touch_thread, nullptr, &thread);
		IOLog("yudi-display: touch thread start=0x%x clients=%u\n", result, clientCalls);
		if (result == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
}

extern "C" void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny, uint64_t maxx, uint64_t maxy)
{
	++frameCount;
	const uint64_t now = mach_absolute_time();
	if (lastFrameTick) {
		const uint64_t gap = ticksToMs(now - lastFrameTick);
		unsigned bucket = 0;
		while (bucket < 8 && gap >= frameEdgesMs[bucket]) {
			++bucket;
		}
		++frameHist[bucket];
	}
	lastFrameTick = now;
	if (frameCount == 1 && !perfThreadStarted) {
		perfThreadStarted = 1;
		thread_t thread = nullptr;
		if (kernel_thread_start(yudi_perf_thread, nullptr, &thread) == KERN_SUCCESS) {
			thread_deallocate(thread);
		}
	}
	if (frameCount <= 8) {
		IOLog("yudi-display: frame %u kind=%u pixels=%llu box=%llu,%llu-%llu,%llu\n",
		      frameCount, kind, count, minx, miny, maxx, maxy);
	}
}

extern "C" void native_legacy_frame_colors_observed(const uint32_t *, const uint64_t *, uint64_t)
{
}

extern "C" void native_legacy_surface_rejected(uint64_t width, uint64_t height, uint32_t format, uint32_t planes,
					      uint64_t stride, uint64_t allocation, uint64_t bytes)
{
	if (swapRejected <= 4) {
		IOLog("yudi-display: surface %llux%llu format=%u planes=%u stride=%llu alloc=%llu bytes=%llu\n",
		      width, height, format, planes, stride, allocation, bytes);
	}
}

extern "C" void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long ordinal)
{
	++pmCalls;
	pmStage = stage;
	pmStatus = status;
	IOLog("yudi-display: pm call=%u stage=%u status=%08x ordinal=%lu\n",
	      pmCalls, stage, static_cast<unsigned>(status), ordinal);
}

extern "C" bool native_legacy_gpu_offer(void *, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t, uint32_t)
{
	// No GPU client exists before [porting/gpu]: the driver copies on the CPU.
	return false;
}

extern "C" void native_legacy_gpu_fallback_observed(int status)
{
	++gpuFallbacks;
	gpuLastStatus = status;
}

extern "C" void native_legacy_vsync_observed(unsigned event, unsigned hz)
{
	vsyncHz = hz;
	switch (event) {
	case 0: ++vsyncArms; break;
	case 1: ++vsyncSent; break;
	case 2: ++vsyncIdle; break;
	case 3: ++vsyncLate; break;
	case 4: ++vsyncStarts; break;
	case 5: ++vsyncRefresh; break;
	default: break;
	}
}

extern "C" void native_legacy_swap_info_dispatch(void *, void *)
{
}

extern "C" __attribute__((noreturn)) void native_legacy_backend_guard(unsigned slot, void *object, void *caller)
{
	guardSlot = slot;
	guardCaller = (uintptr_t)caller;
	panic("NativeLegacyDisplay: leaf=%u caller=%llx stage=%u object=%llx",
	      slot, (unsigned long long)(uintptr_t)caller, displayStage, (unsigned long long)(uintptr_t)object);
}

// The GPU trace ring belongs to the Adreno740 component of the GPU step. Until it
// is part of this kernel these entry points report "disabled" and drop records.
extern "C" int native_gpu_trace_enabled(void)
{
	return 0;
}

extern "C" void native_gpu_trace_record(uint32_t, uint32_t, const uint64_t *, uint32_t)
{
}

// The display driver's optional GPU path asks the Adreno740 driver for fence
// counts (weak imports). No GPU client exists in this step, so there is never a
// submitted or retired fence and every swap takes the CPU copy.
extern "C" bool native_adreno_fences(uint32_t *, uint32_t *)
{
	return false;
}

extern "C" bool native_adreno_fences_detail(uint32_t *, uint32_t *, uint32_t *)
{
	return false;
}

// Called by the xnu hook after the prelinked IOMobileGraphicsFamily is loaded.
extern "C" void native_legacy_display_probe(void)
{
	if (displayStage) {
		return;
	}
	displayStage = 1;
	void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
	if (!handle) {
		IOLog("yudi-display: preModLoad failed\n");
		return;
	}
	native_legacy_display_static_init();
	native_gop_presenter_static_init();
	displayMetaStatus = OSMetaClass::postModLoad(handle);
	if (displayMetaStatus) {
		IOLog("yudi-display: postModLoad failed (%d)\n", displayMetaStatus);
		return;
	}
	PE_Video video = {};
	displayStage = 2;
	if (PE_current_console(&video) || !video.v_baseAddr || !video.v_width || !video.v_height ||
	    video.v_depth != 32 || video.v_rotate || video.v_rowBytes < video.v_width * 4) {
		IOLog("yudi-display: firmware framebuffer unusable\n");
		return;
	}
	// DarwinBoot marks a physical GOP base with bit 0 (C25) and PE_current_console
	// keeps the marked value; XNU's console maps v_baseAddr & ~3. The nub has to
	// carry that same real base: IOKit keeps a range's page offset in its mapping,
	// so a range built from the marked value maps at an odd address and every
	// aligned store through the driver's mapping takes an unaligned data abort.
	videoBase = video.v_baseAddr & ~3ULL;
	videoBytes = (uint64_t)video.v_rowBytes * video.v_height;
	videoWidth = (uint32_t)video.v_width;
	videoHeight = (uint32_t)video.v_height;
	videoRowBytes = (uint32_t)video.v_rowBytes;
	IOService *display = native_legacy_display_allocate();
	displayObject = (uintptr_t)display;
	if (!display) {
		IOLog("yudi-display: allocation failed\n");
		return;
	}
	displayObjectSize = display->getMetaClass()->getClassSize();
	displayParentMatch = display->metaCast("IOMobileFramebufferLegacy") && display->metaCast("IOMobileFramebuffer") &&
			     display->metaCast("IOService");
	displayStage = 3;
	displayInitResult = display->init() ? 1 : 0;
	IOLog("yudi-display: class=%s size=%u parent=%u init=%u fb=%ux%u%u base=%llx\n",
	      display->getMetaClass()->getClassName(), displayObjectSize, displayParentMatch, displayInitResult,
	      videoWidth, videoHeight, videoRowBytes, videoBase);
	unsigned phase = 0;
	if (displayInitResult && bootArgUnsigned("offline-legacy-phase", &phase) && phase >= 2) {
		// IOSurface has to be published first, so keep the instance until the
		// late probe runs after IOKitBSDInit.
		pendingDisplay = display;
		return;
	}
	displayStage = 7;
	display->release();
	displayReleased = 1;
	displayStage = 8;
}

// 6.13.5.10: report the identity userland matching sees, and prove the notification
// mechanism fires for this service (the family's display discovery waits on it).
static bool yudiNotifyFired(void *, void *, IOService *service, IONotifier *)
{
	IOLog("yudi-notify: fired svc=%s class=%s\n",
	      service && service->getName() ? service->getName() : "-",
	      service && service->getMetaClass() ? service->getMetaClass()->getClassName() : "-");
	return true;
}

static void yudiReportRegistry(IOService *display)
{
	unsigned flag = 0;
	if (!bootArgUnsigned("yudi-ioservice", &flag) || !flag) {
		return;
	}
	char path[256] = {};
	int len = sizeof path;
	const bool gotPath = display->getPath(path, &len, gIOServicePlane);
	IOLog("yudi-reg: name=%s class=%s id=%llx path=%s ok=%d\n",
	      display->getName() ? display->getName() : "-",
	      display->getMetaClass() ? display->getMetaClass()->getClassName() : "-",
	      (unsigned long long)display->getRegistryEntryID(), gotPath ? path : "-", gotPath);
	// The same two quantities the family's userland discovery walks: display-subsystem
	// children of /arm-io in the device-tree plane, and services matching
	// IOMobileFramebuffer. backboardd opens one only when both agree.
	unsigned dtDisplays = 0;
	IORegistryEntry *armio = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
	if (armio) {
		OSIterator *children = armio->getChildIterator(gIODTPlane);
		if (children) {
			OSObject *object = nullptr;
			while ((object = children->getNextObject())) {
				IORegistryEntry *child = OSDynamicCast(IORegistryEntry, object);
				OSData *type = child ? OSDynamicCast(OSData, child->getProperty("device_type")) : nullptr;
				if (type && type->getLength() >= sizeof("display-subsystem") &&
				    memcmp(type->getBytesNoCopy(), "display-subsystem", sizeof("display-subsystem")) == 0) {
					++dtDisplays;
				}
			}
			children->release();
		}
		armio->release();
	}
	unsigned services = 0;
	OSDictionary *matching = IOService::serviceMatching("IOMobileFramebuffer");
	if (matching) {
		OSIterator *iterator = IOService::getMatchingServices(matching);
		if (iterator) {
			while (iterator->getNextObject()) {
				++services;
			}
			iterator->release();
		}
		matching->release();
	}
	IOLog("yudi-mfb: dt-displays=%u services=%u dt-attached=%u\n", dtDisplays, services, displayTreeAttached);
	matching = IOService::serviceMatching("IOMobileFramebuffer");
	if (!matching) {
		IOLog("yudi-notify: matching unavailable\n");
		return;
	}
	IONotifier *notifier = IOService::addMatchingNotification(
	    gIOFirstPublishNotification, matching, &yudiNotifyFired, nullptr);
	IOLog("yudi-notify: matching=%u registered=%u\n", services, notifier != nullptr);
	matching->release();
}

// Called by the xnu hook after IOKitBSDInit: the original IOSurface personality
// needs the genuine IOBSD resource, which exists only from here on.
extern "C" void native_legacy_display_late_probe(void)
{
	// This path also runs when pendingDisplay is absent (for example an early
	// framebuffer validation failure), so keep the diagnostic gate first.
	yudiGpuDiagStart();
	yudiCmdDbStart();
	yudiGpuPowerStart();
	yudiGpuClockStart();
	yudiCrashLogStart();
	IOService *display = pendingDisplay;
	if (!display) {
		return;
	}
	pendingDisplay = nullptr;
	surfaceLoadStatus = (uint32_t)OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
	unsigned waitMs = yudi_display::kDefaultSurfaceWaitMs;
	bootArgUnsigned("yudi-surface-wait-ms", &waitMs);
	waitMs = yudi_display::clamp_surface_wait_ms(waitMs);
	surfaceWaitMs = waitMs;
	OSDictionary *matching = IOService::nameMatching("IOCoreSurfaceRoot");
	IOService *surface = nullptr;
	if (matching) {
		surface = yudi_display::wait_for_surface(
		    [matching](uint64_t timeoutNs) {
			    ++surfaceWaitAttempts;
			    return IOService::waitForMatchingService(matching, timeoutNs);
		    },
		    waitMs, yudi_display::kSurfaceSliceNs);
	}
	surfaceFound = surface != nullptr;
	surfaceRootService = (uintptr_t)surface;
	// C78: a surface can only be created through this service's class (the family never
	// calls the IOSurface kext directly). The vtable dump that identified the factory
	// read past this window at ~40 s, before the persistent log opens, and hung with no
	// record; any such dump belongs behind a boot-arg after the log window opens.
	OSSafeReleaseNULL(surface);
	OSSafeReleaseNULL(matching);
	IOLog("yudi-display: surface load=%d found=%u wait_ms=%u attempts=%u\n",
	      (int)surfaceLoadStatus, surfaceFound, surfaceWaitMs, surfaceWaitAttempts);

	if (!surfaceFound) {
		displayStage = 7;
		display->release();
		displayReleased = 1;
		displayStage = 8;
		return;
	}
	// A real firmware framebuffer resource: the addresses and extent come from
	// the GOP handoff, with no invented compatible or panel description.
	displayStage = 4;
	IOService *parent = IOService::getResourceService();
	// A plain service: the original display probes an IOService provider that
	// carries the device memory. An IOPlatformDevice expects the platform expert
	// as its provider (compareName calls it), not the resources (sheng reference).
	IOService *nub = new IOService;
	IODeviceMemory *memory = IODeviceMemory::withRange(videoBase, videoBytes);
	OSArray *ranges = OSArray::withCapacity(1);
	IORegistryEntry *displayTreeParent = nullptr;
	bool nubAttached = false, nubStarted = false, dtAttached = false, attached = false, started = false;
	if (nub && memory && ranges && parent && nub->init()) {
		displayNub = (uintptr_t)nub;
		ranges->setObject(memory);
		nub->setDeviceMemory(ranges);
		nub->setName("NativeGOPFramebuffer");
		nubAttached = nub->attach(parent);
		if (nubAttached) {
			nubStarted = nub->start(parent);
		}
		if (nubStarted) {
			// Discovery chain: the family's userland side walks /arm-io's
			// display-subsystem children and matches the IOMobileFramebuffer under
			// each one. A service that only sits under IOResources is never
			// enumerated (the "backboardd idle, zero open" wall). Publish this nub
			// into the device-tree plane exactly as the reference board does.
			displayTreeParent = IORegistryEntry::fromPath("/arm-io", gIODTPlane);
			const char type[] = "display-subsystem";
			OSData *data = OSData::withBytes(type, sizeof(type));
			if (displayTreeParent && data && nub->setProperty("device_type", data)) {
				nub->setName("gop-display", gIODTPlane);
				dtAttached = nub->attachToParent(displayTreeParent, gIODTPlane);
			}
			OSSafeReleaseNULL(data);
			displayTreeAttached = dtAttached ? 1 : 0;
			IOLog("yudi-display: dt=%u tree=%s\n", dtAttached ? 1 : 0, displayTreeParent ? "/arm-io" : "-");
			if (dtAttached) {
				SInt32 score = 0;
				displayProbeMatch = display->probe(nub, &score) == display;
				if (displayProbeMatch) {
					attached = display->attach(nub);
				}
				if (attached) {
					displayStage = 5;
					started = display->start(nub);
					displayStartResult = started ? 1 : 0;
					IOLog("yudi-display: probe=%u attach=%u start=%u\n", displayProbeMatch, attached, displayStartResult);
				} else {
					IOLog("yudi-display: display did not attach (probe=%u)\n", displayProbeMatch);
				}
			}
		} else {
			IOLog("yudi-display: nub did not start (attach=%u)\n", nubAttached);
		}
		if (started) {
			// Persist from the display timeline even if load_init_program or
			// Data volume preparation never reaches its first checkpoint.
			yudi_log_start();
			startedDisplay = (uintptr_t)display;
			yudiReportRegistry(display);
			unsigned pattern = 0;
			if (bootArgUnsigned("offline-legacy-test-pattern", &pattern) && pattern) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_pattern_thread, nullptr, &thread);
				IOLog("yudi-display: pattern thread start=0x%x\n", result);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			unsigned dpu = 0;
			if (bootArgUnsigned("yudi-dpu", &dpu) && dpu) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_dpu_thread, nullptr, &thread);
				IOLog("yudi-display: dpu thread start=0x%x\n", result);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			unsigned swap = 0;
			if (bootArgUnsigned("yudi-swap", &swap) && swap) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_swap_thread, nullptr, &thread);
				IOLog("yudi-display: swap thread start=0x%x\n", result);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			unsigned sample = 0;
			if (bootArgUnsigned("yudi-bb-sample", &sample) && sample) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_bb_thread, nullptr, &thread);
				IOLog("yudi-display: bb sample thread start=0x%x\n", result);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			// Crash export starts before the surface gate, so a display
			// publication failure cannot hide SpringBoard's report.
			// The periodic writer retries UFS open after late root-layout
			// readiness and checkpoints immediately, not after the first 5 s.
			yudi_log_start();
			unsigned spi = 0;
			if (bootArgUnsigned("yudi-spi", &spi) && spi) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_spi_thread, nullptr, &thread);
				IOLog("yudi-display: spi thread start=0x%x stage=%u\n", result, spi);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			unsigned keyboard = 0;
			if (bootArgUnsigned("yudi-kb", &keyboard) && keyboard) {
				const kern_return_t kbStatus = yudi_keyboard_probe();
				IOLog("yudi-display: keyboard thread rc=0x%x stage=%u\n",
				      kbStatus, keyboard);
			}
			unsigned persist = 0;
			if (bootArgUnsigned("yudi-persist", &persist) && persist) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_persist_thread, nullptr, &thread);
				IOLog("yudi-display: persist thread start=0x%x\n", result);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			unsigned backlight = 0;
			if (bootArgUnsigned("backlight", &backlight) && backlight) {
				thread_t thread = THREAD_NULL;
				const kern_return_t result = kernel_thread_start(yudi_backlight_thread, nullptr, &thread);
				IOLog("yudi-display: backlight thread start=0x%x\n", result);
				if (result == KERN_SUCCESS) {
					thread_deallocate(thread);
				}
			}
			displayStage = 10;
			return;
		}
	}
	displayStage = 6;
	if (started) {
		display->stop(nub);
	}
	if (attached) {
		display->detach(nub);
	}
	if (dtAttached) {
		nub->detachFromParent(displayTreeParent, gIODTPlane);
	}
	if (nubStarted) {
		nub->stop(parent);
	}
	if (nubAttached) {
		nub->detach(parent);
	}
	OSSafeReleaseNULL(displayTreeParent);
	OSSafeReleaseNULL(ranges);
	OSSafeReleaseNULL(memory);
	OSSafeReleaseNULL(nub);
	displayStage = 7;
	display->release();
	displayReleased = 1;
	displayStage = 8;
	IOLog("yudi-display: not published (stage=%u)\n", displayStage);
}
