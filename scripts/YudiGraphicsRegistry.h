// SPDX-License-Identifier: MIT
// Bounded name classification for the read-only graphics registry snapshot.
#ifndef YUDI_GRAPHICS_REGISTRY_H
#define YUDI_GRAPHICS_REGISTRY_H

#include <stddef.h>

namespace yudi_graphics {

inline char ascii_lower(char c)
{
	return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

inline bool contains_ci(const char *text, const char *needle)
{
	if (!text || !needle || !needle[0]) {
		return false;
	}
	for (size_t i = 0; text[i]; ++i) {
		size_t j = 0;
		while (needle[j] && text[i + j] &&
		    ascii_lower(text[i + j]) == ascii_lower(needle[j])) {
			++j;
		}
		if (!needle[j]) {
			return true;
		}
	}
	return false;
}

// These names identify services worth recording, not firmware readiness or
// command submission capability. GPU matches FDT clock nodes as well as the
// accelerator classes; the caller also records the provider name and entry ID.
inline bool is_interesting_name(const char *name)
{
	static const char *const needles[] = {
		"gpu", "agx", "accelerator", "eagl", "opengles", "metal",
	};
	if (!name || !name[0]) {
		return false;
	}
	for (const char *needle : needles) {
		if (contains_ci(name, needle)) {
			return true;
		}
	}
	return false;
}

inline bool same_category(const char *a, const char *b)
{
	if (!a || !b) {
		return a == b;
	}
	size_t i = 0;
	while (a[i] && a[i] == b[i]) {
		++i;
	}
	return a[i] == b[i];
}

}  // namespace yudi_graphics

#endif
