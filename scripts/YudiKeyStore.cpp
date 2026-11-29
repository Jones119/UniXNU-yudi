// SPDX-License-Identifier: BSD-2-Clause-Patent
// yudi board glue for the AppleKeyStoreState component.
//
// The component (drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp) implements
// the IOKit service and user client that libaks/MKBEventsRegister match, but it
// gets its platform facts from the board: whether the state service is enabled,
// the lock state it reports, the identity the software key wrapping is derived
// from, and the counters the probe prints. This translation unit provides those
// six hooks and publishes the service before launchd runs, the same way
// ShengPlatformPower.cpp publishes the ApplePMGRNub.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOLib.h>
#include <pexpert/pexpert.h>

extern "C" IOService *native_keyevents_allocate(void);

namespace {
bool state_enabled;
uint32_t state_lock = 3;   // 3 = no passcode (the board has no keybag)
uint32_t state_calls;
uint32_t state_opens;
uint32_t state_refused;
constexpr size_t kIdentityBytes = 8;  // /chosen/unique-chip-id is one little-endian u64

bool boot_arg_u32(const char *name, uint32_t *out)
{
	unsigned value = 0;
	if (!PE_parse_boot_argn(name, &value, sizeof value)) {
		return false;
	}
	*out = value;
	return true;
}
}  // namespace

extern "C" bool native_aks_state_enabled(void)
{
	return state_enabled;
}

extern "C" uint32_t native_aks_lock_state(void)
{
	return state_lock;
}

extern "C" void native_keyevents_open_refused(void)
{
	if (++state_refused == 1) {
		IOLog("yudi-aks: open refused (aks=%u)\n", state_enabled ? 1u : 0u);
	}
}

extern "C" void native_aks_opened(void)
{
	++state_opens;
	if (state_opens == 1) {
		IOLog("yudi-aks: user client opened\n");
	}
}

extern "C" void native_aks_call(uint32_t selector, int32_t result)
{
	++state_calls;
	if (state_calls <= 8) {
		IOLog("yudi-aks: selector %u -> 0x%x\n", selector, static_cast<unsigned>(result));
	}
}

extern "C" size_t native_aks_device_id(uint8_t *out, size_t capacity)
{
	if (!out || capacity < kIdentityBytes) {
		return 0;
	}
	if (!PE_get_default("unique-chip-id", out, static_cast<unsigned int>(kIdentityBytes))) {
		return 0;
	}
	return kIdentityBytes;
}

// Called once from load_init_program() before launchd is exec'd, after IOKit and
// the APFS volumes are up: the userspace keybag and media-library services look
// the service up from here on.
extern "C" void yudi_aks_run(void)
{
	uint32_t enabled = 0;
	if (!boot_arg_u32("aks", &enabled) || !enabled) {
		return;
	}
	uint32_t lock = 0;
	state_lock = boot_arg_u32("aks-sls", &lock) ? lock : 3;
	state_enabled = true;

	IOService *platform = IOService::getPlatform();
	IOService *service = native_keyevents_allocate();
	// new only constructs the object: IORegistryEntry::init() is what allocates
	// the ExpansionData that attachToParent() dereferences (IORegistryEntry.cpp:298, 2081).
	// ShengPlatformPower.cpp publishes its nub the same way.
	if (!platform || !service || !service->init() || !service->attach(platform) ||
	    !service->start(platform)) {
		IOLog("yudi-aks: publish failed (platform %p, service %p)\n", platform, service);
		return;
	}
	service->registerService(kIOServiceSynchronous);

	OSDictionary *matching = IOService::serviceMatching("AppleKeyStore");
	IOService *matched = matching ? IOService::waitForMatchingService(matching, 1000000) : nullptr;
	OSSafeReleaseNULL(matching);
	if (matched != service) {
		IOLog("yudi-aks: service is not discoverable\n");
		OSSafeReleaseNULL(matched);
		return;
	}
	IOLog("yudi-aks: AppleKeyStore published (%p), sls=%u\n", service, state_lock);
	OSSafeReleaseNULL(matched);
	// The service stays retained for the life of the boot: tearing it down would
	// invalidate user clients that libaks keeps open.
}
