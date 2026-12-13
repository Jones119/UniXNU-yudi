// SPDX-License-Identifier: MIT
// Host-testable report selection policy for the yudi crash exporter.
#ifndef YUDI_CRASH_SELECTION_H
#define YUDI_CRASH_SELECTION_H

#include <stdint.h>

namespace yudi_crash {

constexpr uint64_t kJsonNotFound = ~static_cast<uint64_t>(0);

inline uint64_t find_json_key(const char *data, uint64_t length,
    const char *key, uint64_t start = 0)
{
	if (!data || !key || start >= length) {
		return kJsonNotFound;
	}
	uint64_t key_length = 0;
	while (key[key_length]) {
		++key_length;
	}
	if (key_length > length) {
		return kJsonNotFound;
	}
	for (uint64_t i = start; i + key_length <= length; ++i) {
		bool equal = true;
		for (uint64_t j = 0; j < key_length; ++j) {
			if (data[i + j] != key[j]) {
				equal = false;
				break;
			}
		}
		if (equal) {
			return i;
		}
	}
	return kJsonNotFound;
}

// Locate the value of the first "triggered":true key after start. The search
// starts after start so callers can resume from a previous match. Whitespace
// around the colon is accepted; this deliberately does not parse arbitrary
// JSON or accept string occurrences as a full document parser would.
inline uint64_t find_triggered_thread(const char *data, uint64_t length,
    uint64_t start = kJsonNotFound)
{
	const uint64_t key_length = 11;  // "triggered"
	uint64_t cursor = start == kJsonNotFound ? 0 : start + 1;
	while (cursor < length) {
		const uint64_t key = find_json_key(data, length, "\"triggered\"", cursor);
		if (key == kJsonNotFound || key + key_length > length) {
			break;
		}
		uint64_t pos = key + key_length;
		while (pos < length && (data[pos] == ' ' || data[pos] == '\t' ||
			data[pos] == '\n' || data[pos] == '\r')) {
			++pos;
		}
		if (pos < length && data[pos] == ':') {
			++pos;
			while (pos < length && (data[pos] == ' ' || data[pos] == '\t' ||
				data[pos] == '\n' || data[pos] == '\r')) {
				++pos;
			}
			const char true_text[] = "true";
			bool is_true = pos + 4 <= length;
			for (unsigned i = 0; is_true && i < 4; ++i) {
				is_true = data[pos + i] == true_text[i];
			}
			if (is_true) {
				return key;
			}
		}
		cursor = key + 1;
	}
	return kJsonNotFound;
}

inline bool unchanged_report(const char *path, uint64_t size,
    const char *exported_path, uint64_t exported_size)
{
	if (!path || !exported_path || !exported_path[0] || size != exported_size) {
		return false;
	}
	for (unsigned i = 0;; ++i) {
		if (path[i] != exported_path[i]) {
			return false;
		}
		if (!path[i]) {
			return true;
		}
	}
}

// Return the stage-th item in the ordered, nonempty, unique candidate list.
// Stage zero is the preferred process, stage one the iconservicesagent
// candidate, and stage two the newest report from any process. Keeping this
// independent of VFS duplicate state lets the caller advance after either an
// unchanged or unreadable report without skipping later candidates.
inline const char *select_report(const char *preferred, const char *target,
    const char *any, unsigned stage)
{
	const char *candidates[3] = { preferred, target, any };
	const char *seen[3] = {};
	unsigned unique = 0;
	for (const char *candidate : candidates) {
		if (!candidate || !candidate[0]) {
			continue;
		}
		bool duplicate = false;
		for (unsigned i = 0; i < unique; ++i) {
			unsigned j = 0;
			while (candidate[j] && candidate[j] == seen[i][j]) {
				++j;
			}
			if (candidate[j] == seen[i][j]) {
				duplicate = true;
				break;
			}
		}
		if (duplicate) {
			continue;
		}
		seen[unique++] = candidate;
		if (stage-- == 0) {
			return candidate;
		}
	}
	return nullptr;
}

}  // namespace yudi_crash

#endif  // YUDI_CRASH_SELECTION_H
