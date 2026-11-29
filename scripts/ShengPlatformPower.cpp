// SPDX-License-Identifier: MIT
// Board-side ApplePMGR bridge for yudi (SM8475).
//
// Adapted from the yudi reference port (admin/Unixnu, yudi branch 4685bf62,
// scripts/ShengPlatformPower.cpp), reduced to what this bring-up needs: the
// original ApplePMGR storage/vtable ABI and the publication of the original
// ApplePMGRNub class over it.
//
// yudi (SM8475) has no Apple PMGR device, so com.apple.driver.ApplePMGR never
// publishes an ApplePMGRNub. The unmodified AMFI kext waits for that class and
// panics with "AMFI: No PMGR?" (ConfigurationSettings.cpp:235). This file
// publishes the original nub class over a provider with the exact original
// storage size and vtable layout; every power operation that this board would
// otherwise inherit is guarded and panics. The AON read/write pair keeps the
// original implementation (read returns 0xffffffff, write is a no-op), which is
// the contract AMFI's read/OR/write sequence expects. No clock, reset, idle or
// sleep operation is implemented.
#include "OriginalPMGRABI.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/libkern.h>
#include <kern/debug.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
kern_return_t OSKextLoadKextWithIdentifier(const char *);
/* The compiler's static initializer, globalized by build-platform-power.py so
 * the class is registered from sheng_pmgr_run() instead of kernel init time. */
void sheng_pmgr_static_init(void) __asm__("__GLOBAL__sub_I_ShengPlatformPower.cpp");
IOService *sheng_original_pmgr_nub_create(IORegistryEntry *, ApplePMGR *);
uint32_t sheng_original_pmgr_nub_read(IOService *);
void sheng_original_pmgr_nub_write(IOService *, uint64_t);
}

__attribute__((noreturn)) static void unavailable(unsigned slot)
{
	panic("ShengPlatformPower: unimplemented operation %u", slot);
}

class ShengPlatformPower : public ApplePMGR {
	OSDeclareDefaultStructors(ShengPlatformPower)
public:
	void enableCPUCore(unsigned, uint64_t) override { unavailable(168); }
	void enableCPUCore(unsigned) override { unavailable(169); }
	void disableCPUCore(unsigned) override { unavailable(170); }
	void enableCPUCluster(unsigned) override { unavailable(171); }
	void disableCPUCluster(unsigned) override { unavailable(172); }
	void initCPUIdle(ml_processor_info_t *) override { unavailable(173); }
	void enterCPUIdle(UInt64 *) override { unavailable(174); }
	void exitCPUIdle(UInt64 *) override { unavailable(175); }
	void updateCPUIdle(UInt64 *) override { unavailable(176); }
#include "GuardedPMGRSlots.inc"
};
OSDefineMetaClassWithInit(ShengPlatformPower, ApplePMGR, )
OSMetaClassConstructorInit(ShengPlatformPower, ApplePMGR, )
OSDefineBasicStructors(ShengPlatformPower, ApplePMGR)
// The original object's storage exceeds kalloc_type's 16 KiB size limit; use
// XNU's zeroed, size-aware OSObject heap allocation pair.
void *ShengPlatformPower::operator new(size_t size) { return OSObject::operator new(size); }
void ShengPlatformPower::operator delete(void *memory, size_t size)
{
	OSObject::operator delete(memory, size);
}
static_assert(sizeof(ShengPlatformPower) == 0x4b8a8, "Exact original provider storage");

static const OSMetaClass *lookup(const char *text)
{
	const OSSymbol *name = OSSymbol::withCString(text);
	const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
	OSSafeReleaseNULL(name);
	return meta;
}

extern "C" void sheng_pmgr_run(void)
{
	unsigned mode = 0;
	if (!PE_parse_boot_argn("pmgr", &mode, sizeof(mode)) || !mode) return;
	if (mode != 2) {
		IOLog("yudi-pmgr: mode %u is not the publish mode\n", mode);
		return;
	}
	kern_return_t result = OSKextLoadKextWithIdentifier("com.apple.driver.ApplePMGR");
	if (result) {
		IOLog("yudi-pmgr: ApplePMGR load failed: 0x%x\n", result);
		return;
	}
	// The kext registered both meta classes; confirm their exact original ABI
	// before any object is built from them.
	const OSMetaClass *parent = lookup("ApplePMGR"), *nubMeta = lookup("ApplePMGRNub");
	if (!parent || parent != &ApplePMGR::gMetaClass || parent->getClassSize() != 0x4b8a8 ||
	    !nubMeta || nubMeta->getClassSize() != 0x740) {
		IOLog("yudi-pmgr: class ABI mismatch (parent %p, nub %p)\n", parent, nubMeta);
		return;
	}
	void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
	if (!handle) {
		IOLog("yudi-pmgr: preModLoad failed\n");
		return;
	}
	sheng_pmgr_static_init();
	result = OSMetaClass::postModLoad(handle);
	if (result) {
		IOLog("yudi-pmgr: postModLoad failed: 0x%x\n", result);
		return;
	}
	ShengPlatformPower *provider = new ShengPlatformPower;
	IORegistryEntry *description = new IORegistryEntry;
	if (!provider || !description || !provider->init() || !description->init()) {
		IOLog("yudi-pmgr: provider allocation failed\n");
		return;
	}
	// Empty resource description: no Apple register map or device capabilities.
	description->setName("yudi-platform-power");
	IOService *nub = sheng_original_pmgr_nub_create(description, provider);
	if (!nub || nub->getMetaClass() != nubMeta || !provider->metaCast("ApplePMGR")) {
		IOLog("yudi-pmgr: original nub creation failed\n");
		return;
	}
	uintptr_t bound = 0;
	memcpy(&bound, reinterpret_cast<const char *>(nub) + 0x88, sizeof(bound));
	if (bound != reinterpret_cast<uintptr_t>(provider)) {
		IOLog("yudi-pmgr: nub bound provider %p != %p\n", reinterpret_cast<void *>(bound), provider);
		return;
	}
	uint32_t value = sheng_original_pmgr_nub_read(nub);
	sheng_original_pmgr_nub_write(nub, uint64_t(value | 4));
	if (value != 0xffffffff || sheng_original_pmgr_nub_read(nub) != 0xffffffff) {
		IOLog("yudi-pmgr: AON contract %x, refused\n", value);
		return;
	}
	IOService *platform = IOService::getPlatform();
	if (!platform || !provider->attach(platform) || !provider->start(platform)) {
		IOLog("yudi-pmgr: provider start failed\n");
		return;
	}
	if (!nub->attach(provider) || !nub->start(provider)) {
		IOLog("yudi-pmgr: nub start failed\n");
		return;
	}
	provider->registerService(kIOServiceSynchronous);
	nub->registerService(kIOServiceSynchronous);
	OSDictionary *matching = IOService::serviceMatching("ApplePMGRNub");
	IOService *matched = matching ? IOService::waitForMatchingService(matching, 1000000) : nullptr;
	OSSafeReleaseNULL(matching);
	if (matched != nub || matched->getMetaClass() != nubMeta) {
		IOLog("yudi-pmgr: nub is not discoverable\n");
		return;
	}
	IOLog("yudi-pmgr: ApplePMGRNub published (%p), AON %x\n", nub, value);
	OSSafeReleaseNULL(matched);
	// The provider, nub and description stay retained for the life of the boot:
	// this release path never runs, so the original kext's teardown is not used.
}

// ---- SystemOS volume lookup for the read-only root union -------------------
// The kernel-side instrument (patches/xnu/yudi-systemos-union.patch) composes
// the SHNGROOT SystemOS window over "/" before launchd starts, so the dyld
// shared cache and the /usr/lib stubs resolve. APFS publishes every mounted
// volume as an IOMedia carrying the volume UUID. The UUID below is read from
// this repository's own userdata image (fsapfsinfo on the SystemOS window,
// volume name "DawnUpdate21H461.J120J121J207J208SystemCryptex"), not taken from
// another port. A missing volume or a media without a BSD name returns 0 and
// the caller reports it.
extern "C" int yudi_systemos_device(char *path, size_t path_size)
{
	static const char *const volume_uuid = "8846FE78-2910-4297-AF97-D59BB6F8FC16";
	if (!path || path_size < 8) {
		return 0;
	}
	OSDictionary *matching = OSDictionary::withCapacity(2);
	OSDictionary *properties = OSDictionary::withCapacity(1);
	OSString *provider = OSString::withCString("IOMedia");
	OSString *uuid = OSString::withCString(volume_uuid);
	if (!matching || !properties || !provider || !uuid) {
		OSSafeReleaseNULL(matching);
		OSSafeReleaseNULL(properties);
		OSSafeReleaseNULL(provider);
		OSSafeReleaseNULL(uuid);
		return 0;
	}
	bool ok = properties->setObject("UUID", uuid) && matching->setObject("IOProviderClass", provider) &&
	    matching->setObject("IOPropertyMatch", properties);
	OSSafeReleaseNULL(provider);
	OSSafeReleaseNULL(uuid);
	OSSafeReleaseNULL(properties);
	if (!ok) {
		OSSafeReleaseNULL(matching);
		return 0;
	}
	IOService *media = IOService::waitForMatchingService(matching, 10ULL * 1000 * 1000 * 1000);
	OSSafeReleaseNULL(matching);
	if (!media) {
		IOLog("yudi-systemos: no APFS media for %s\n", volume_uuid);
		return 0;
	}
	OSString *name = OSDynamicCast(OSString, media->getProperty(kIOBSDNameKey));
	if (!name || name->getLength() == 0 || name->getLength() + 6 > path_size) {
		IOLog("yudi-systemos: media without a usable BSD name\n");
		media->release();
		return 0;
	}
	snprintf(path, path_size, "/dev/%s", name->getCStringNoCopy());
	IOLog("yudi-systemos: %s is %s\n", volume_uuid, path);
	media->release();
	return 1;
}
