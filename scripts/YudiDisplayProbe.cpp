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
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOService.h>
#include <kern/task.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <sys/proc.h>

extern "C" kmod_info_t g_kernel_kmod_info;
extern "C" void native_legacy_display_static_init(void) __asm__("__GLOBAL__sub_I_NativeLegacyDisplay.cpp");
extern "C" IOService *native_legacy_display_allocate(void);
extern "C" void native_gop_presenter_static_init(void) __asm__("__GLOBAL__sub_I_NativeGOPPresenter.cpp");

namespace {

volatile uint32_t displayStage;
volatile uint32_t displayObjectSize;
volatile uint32_t displayParentMatch;
volatile uint32_t displayInitResult;
volatile uint32_t displayProbeMatch;
volatile uint32_t displayStartResult;
volatile uint32_t displayReleased;
volatile int32_t displayMetaStatus = -1;
volatile uint64_t displayObject;
volatile uint64_t displayNub;
volatile uint64_t videoBase;
volatile uint64_t videoBytes;
volatile uint32_t videoWidth;
volatile uint32_t videoHeight;
volatile uint32_t videoRowBytes;
volatile uint32_t gopWidth;
volatile uint32_t gopHeight;
volatile uint32_t gopMappings;
volatile uint32_t surfaceLoadStatus;
volatile uint32_t surfaceFound;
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
volatile uint32_t gpuFallbacks;
volatile int32_t gpuLastStatus;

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

extern "C" void native_legacy_copy_timing_observed(uint64_t ticks, uint64_t bytes)
{
	++copyCalls;
	copyTicks += ticks;
	copyBytes += bytes;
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

extern "C" void native_legacy_client_observed(IOReturn status, IOUserClient *client)
{
	IOLog("yudi-display: client %s pid=%d status=%08x\n",
	      client ? client->getMetaClass()->getClassName() : "none", clientPid, (unsigned)status);
}

extern "C" void native_legacy_frame_observed(unsigned kind, uint64_t count, uint64_t minx, uint64_t miny, uint64_t maxx, uint64_t maxy)
{
	++frameCount;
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

extern "C" void native_legacy_pm_observed(unsigned stage, IOReturn status, unsigned long)
{
	++pmCalls;
	pmStage = stage;
	pmStatus = status;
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
	videoBase = video.v_baseAddr;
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

// Called by the xnu hook after IOKitBSDInit: the original IOSurface personality
// needs the genuine IOBSD resource, which exists only from here on.
extern "C" void native_legacy_display_late_probe(void)
{
	IOService *display = pendingDisplay;
	if (!display) {
		return;
	}
	pendingDisplay = nullptr;
	surfaceLoadStatus = (uint32_t)OSKextLoadKextWithIdentifier("com.apple.iokit.IOSurface");
	OSDictionary *matching = IOService::nameMatching("IOCoreSurfaceRoot");
	IOService *surface = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
	surfaceFound = surface != nullptr;
	OSSafeReleaseNULL(surface);
	OSSafeReleaseNULL(matching);
	IOLog("yudi-display: surface load=%d found=%u\n", (int)surfaceLoadStatus, surfaceFound);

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
	IOPlatformDevice *nub = new IOPlatformDevice;
	IODeviceMemory *memory = IODeviceMemory::withRange(videoBase, videoBytes);
	OSArray *ranges = OSArray::withCapacity(1);
	bool nubAttached = false, nubStarted = false, attached = false, started = false;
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
		} else {
			IOLog("yudi-display: nub did not start (attach=%u)\n", nubAttached);
		}
		if (started) {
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
	if (nubStarted) {
		nub->stop(parent);
	}
	if (nubAttached) {
		nub->detach(parent);
	}
	OSSafeReleaseNULL(ranges);
	OSSafeReleaseNULL(memory);
	OSSafeReleaseNULL(nub);
	displayStage = 7;
	display->release();
	displayReleased = 1;
	displayStage = 8;
	IOLog("yudi-display: not published (stage=%u)\n", displayStage);
}
