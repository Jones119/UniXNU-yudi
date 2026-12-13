// SPDX-License-Identifier: MIT
// Host-testable startup policy for the yudi display probe. This header has no
// XNU dependencies so timeout and one-shot semantics can be tested without a
// kernel build.
#ifndef YUDI_DISPLAY_STARTUP_H
#define YUDI_DISPLAY_STARTUP_H

#include <stdint.h>

namespace yudi_display {

constexpr unsigned kDefaultSurfaceWaitMs = 15000;
constexpr unsigned kMaxSurfaceWaitMs = 60000;
constexpr uint64_t kSurfaceSliceNs = 1000000000ULL;

inline unsigned clamp_surface_wait_ms(unsigned requested)
{
	if (requested == 0) {
		return kDefaultSurfaceWaitMs;
	}
	return requested > kMaxSurfaceWaitMs ? kMaxSurfaceWaitMs : requested;
}

inline unsigned surface_wait_slices(unsigned wait_ms, unsigned slice_ms = 1000)
{
	if (wait_ms == 0 || slice_ms == 0) {
		return 0;
	}
	return (wait_ms + slice_ms - 1) / slice_ms;
}

// The matcher returns a retained service on success and null on timeout. Keep
// each call bounded: XNU's waitForMatchingService() performs one lookup and one
// sleep. A late IOSurface publication can therefore be observed by a later
// call without weakening the final failure path.
template <typename Match>
auto wait_for_surface(Match &&match, unsigned wait_ms, uint64_t slice_ns)
    -> decltype(match(slice_ns))
{
	using Service = decltype(match(slice_ns));
	if (slice_ns == 0) {
		return nullptr;
	}
	const uint64_t total_ns = static_cast<uint64_t>(wait_ms) * 1000000ULL;
	const unsigned slices = static_cast<unsigned>((total_ns + slice_ns - 1) / slice_ns);
	for (unsigned attempt = 0; attempt < slices; ++attempt) {
		const uint64_t elapsed_ns = static_cast<uint64_t>(attempt) * slice_ns;
		const uint64_t remaining_ns = total_ns - elapsed_ns;
		const uint64_t timeout_ns = remaining_ns < slice_ns ? remaining_ns : slice_ns;
		Service service = match(timeout_ns);
		if (service) {
			return service;
		}
	}
	return nullptr;
}

// Set state only after a successful thread start. A failed start leaves the
// gate clear so a later probe invocation can retry exactly once.
template <typename State, typename Start>
bool start_once(State &state, Start &&start)
{
	if (state) {
		return false;
	}
	if (!start()) {
		return false;
	}
	state = 1;
	return true;
}

}  // namespace yudi_display

#endif  // YUDI_DISPLAY_STARTUP_H
