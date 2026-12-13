// SPDX-License-Identifier: MIT
// Board crash-report exporter for yudi (spec 6.13.6).
//
// SpringBoard traps 15 times at the same pc: FrontBoardServices + 0xF744, the
// display mode/config validator at unslid 0x19f3d0500, block +0x244. The cache
// carries no usable name or string for it (C101): the local symbol is literally
// "<redacted>" and the format-string pages (0x1e7a9b008 / 0x1e7a9bf68) are not
// mapped in the extracted cache. The assertion is a userland one, so the only
// remaining source of its text and of the failing registers is the process
// crash report that ReportCrash writes to the Data volume.
//
// This file is that exporter: enumerate the CrashReporter directories, take the
// newest SpringBoard*.ips, read it and copy the interesting parts into XNU's
// message ring. scripts/YudiBootLog.cpp already mirrors that ring into the
// persistent window, so the recovery image's adb reads the report back without
// any userland helper running on the board.
//
// The .ips body is usually one very long JSON line, so the output is a set of
// bounded windows around key occurrences rather than whole lines.
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/dirent.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/uio_internal.h>
#include <sys/vnode.h>
#include <sys/vnode_internal.h>
#include <sys/vnode_if.h>

#include "YudiCrashSelection.h"
#include "YudiGraphicsRegistry.h"

namespace {

// Bounded so a corrupt directory or a huge report still leaves the thread and
// the message ring healthy.
constexpr uint64_t kDirBytes = 128 * 1024;
constexpr uint64_t kFileBytes = 1024 * 1024;
constexpr unsigned kMaxEntries = 4096;
constexpr unsigned kMaxRounds = 8;
constexpr unsigned kMaxHits = 3;
constexpr unsigned kMaxWindows = 120;
constexpr uint64_t kBefore = 64;
constexpr uint64_t kAfter = 240;

// The sampler rescans the same directory several times. Export an unchanged
// report only once so stale watchdog JSON cannot push Setup evidence out of
// the message ring. A new path or changed size is treated as a new report.
static char exportedPath[256];
static uint64_t exportedSize;
static char exportedTargetPath[256];
static uint64_t exportedTargetSize;
static char exportedAnyPath[256];
static uint64_t exportedAnySize;

// First entry that exists wins; the rest are only reported.
const char *const kDirs[] = {
	"/private/var/mobile/Library/Logs/CrashReporter",
	"/private/var/mobile/Library/Logs/CrashReporter/DiagnosticLogs",
	"/private/var/mobile/Library/Logs/CrashReporter/Retired",
	"/private/var/logs/CrashReporter",
	"/private/var/root/Library/Logs/CrashReporter",
};

const char *const kKeys[] = {
	"\"bug_type\"", "\"procName\"", "\"timestamp\"", "\"exception\"",
	"\"termination\"", "\"faultingThread\"", "\"symbol\"", "\"imageOffset\"",
	"\"pc\"", "\"lr\"", "\"fp\"", "\"sp\"", "\"cpsr\"", "\"esr\"",
	"FrontBoardServices", "FBSDisplay", "lastExceptionBacktrace",
};

bool printable(char c)
{
	return c >= 0x20 && c < 0x7f;
}

// libkern has no strstr, and the match is one bounded substring test.
bool contains(const char *hay, const char *needle)
{
	const size_t n = strlen(needle);
	if (n == 0) {
		return true;
	}
	for (const char *p = hay; *p; ++p) {
		if (strncmp(p, needle, n) == 0) {
			return true;
		}
	}
	return false;
}

// Copy a directory entry name into a NUL-terminated buffer.
void entryName(const struct dirent *de, char *out, size_t outlen)
{
	size_t len = de->d_namlen;
	if (len == 0) {
		len = strlen(de->d_name);
	}
	if (len >= outlen) {
		len = outlen - 1;
	}
	memcpy(out, de->d_name, len);
	out[len] = 0;
}

struct ReportPicks {
	char preferred[256];
	char target[256];
	char any[256];
};

// Walk one CrashReporter directory and keep the lexicographically largest
// <prefix>*.ips (iOS embeds the timestamp in the name), the newest
// iconservicesagent report, and the newest report from any process.
// ReportCrash may also rename a report to *.ips.synced, so any name that
// contains ".ips" is a candidate; names are echoed for unexpected layouts.
errno_t listPick(vnode_t dvp, const char *prefix, ReportPicks *picks,
    char *names, size_t nameslen, uint32_t *seen)
{
	char *buf = static_cast<char *>(IOMalloc((vm_size_t)kDirBytes));
	if (!buf) {
		return ENOMEM;
	}
	errno_t err = 0;
	off_t offset = 0;
	unsigned count = 0, rounds = 0;
	picks->preferred[0] = 0;
	picks->target[0] = 0;
	picks->any[0] = 0;
	names[0] = 0;
	while (rounds++ < kMaxRounds && count < kMaxEntries) {
		uio_t uio = uio_create(1, offset, UIO_SYSSPACE, UIO_READ);
		if (!uio) {
			err = ENOMEM;
			break;
		}
		uio_addiov(uio, (uintptr_t)buf, kDirBytes);
		int eofflag = 0, numdirent = 0;
		err = VNOP_READDIR(dvp, uio, 0, &eofflag, &numdirent, vfs_context_kernel());
		const uint64_t got = kDirBytes - (uint64_t)uio_resid(uio);
		offset = uio_offset(uio);
		uio_free(uio);
		if (err) {
			break;
		}
		for (uint64_t pos = 0; pos + sizeof(struct dirent) <= got && count < kMaxEntries;) {
			const struct dirent *de = reinterpret_cast<const struct dirent *>(buf + pos);
			if (de->d_reclen == 0 || pos + de->d_reclen > got) {
				break;
			}
			char name[256];
			entryName(de, name, sizeof name);
			++count;
			++*seen;
			if (*seen <= 8 && name[0]) {
				if (names[0]) {
					strlcat(names, ",", nameslen);
				}
				strlcat(names, name, nameslen);
			}
			if (!contains(name, ".ips")) {
				pos += de->d_reclen;
				continue;
			}
			if (strncmp(name, prefix, strlen(prefix)) == 0 &&
			    (picks->preferred[0] == 0 ||
			     strncmp(name, picks->preferred, sizeof picks->preferred) > 0)) {
				strlcpy(picks->preferred, name, sizeof picks->preferred);
			}
			const char target_prefix[] = "iconservicesagent";
			if (strncmp(name, target_prefix, strlen(target_prefix)) == 0 &&
			    (picks->target[0] == 0 ||
			     strncmp(name, picks->target, sizeof picks->target) > 0)) {
				strlcpy(picks->target, name, sizeof picks->target);
			}
			if (picks->any[0] == 0 ||
			    strncmp(name, picks->any, sizeof picks->any) > 0) {
				strlcpy(picks->any, name, sizeof picks->any);
			}
			pos += de->d_reclen;
		}
		if (eofflag || numdirent == 0 || got == 0) {
			break;
		}
	}
	IOFree(buf, (vm_size_t)kDirBytes);
	return err;
}

// Read at most kFileBytes of a report. Returns the bytes read, or a negative
// errno; *size is the file's real size.
int readReport(const char *path, char *data, uint64_t *size)
{
	vfs_context_t ctx = vfs_context_kernel();
	vnode_t vp = NULLVP;
	*size = 0;
	errno_t err = vnode_lookup(path, 0, &vp, ctx);
	if (err) {
		return -err;
	}
	struct vnode_attr va;
	VATTR_INIT(&va);
	VATTR_WANTED(&va, va_data_size);
	err = vnode_getattr(vp, &va, ctx);
	if (err) {
		vnode_put(vp);
		return -err;
	}
	*size = va.va_data_size;
	const uint64_t len = *size > kFileBytes ? kFileBytes : *size;
	if (len == 0) {
		vnode_put(vp);
		return 0;
	}
	const int rd = vn_rdwr(UIO_READ, vp, data, (int)len, 0, UIO_SYSSPACE, 0,
	    vfs_context_ucred(ctx), NULL, NULL);
	vnode_put(vp);
	return rd ? rd : (int)len;
}

unsigned scanKey(const char *key, const char *data, uint64_t len, unsigned printed)
{
	const size_t klen = strlen(key);
	unsigned hits = 0;
	for (uint64_t i = 0; i + klen <= len && hits < kMaxHits && printed < kMaxWindows; ++i) {
		if (data[i] != key[0] || memcmp(data + i, key, klen) != 0) {
			continue;
		}
		++hits;
		const uint64_t from = i > kBefore ? i - kBefore : 0;
		uint64_t to = i + kAfter < len ? i + kAfter : len;
		if (to > from + 300) {
			to = from + 300;
		}
		char window[320];
		uint64_t n = to - from;
		if (n >= sizeof window) {
			n = sizeof window - 1;
		}
		for (uint64_t j = 0; j < n; ++j) {
			const char c = data[from + j];
			window[j] = printable(c) ? c : (c == '\n' || c == '\t' ? ' ' : '.');
		}
		window[n] = 0;
		IOLog("yudi-crash: [%s@%llu] %s\n", key, (unsigned long long)i, window);
		++printed;
		i += klen - 1;
	}
	return printed;
}

// Print a bounded raw JSON range in log-sized chunks. This is used for the
// triggered thread and usedImages because the generic key scan intentionally
// keeps only the first few hits and cannot reconstruct the register array.
unsigned logJsonRange(const char *tag, const char *data, uint64_t len,
    uint64_t start, uint64_t span, unsigned printed)
{
	if (start >= len || printed >= kMaxWindows) {
		return printed;
	}
	uint64_t pos = start;
	const uint64_t end = start + span < len ? start + span : len;
	unsigned part = 0;
	while (pos < end && printed < kMaxWindows) {
		// Keep the prefix plus payload comfortably below the kernel log
		// line buffer so long register/JSON ranges are not truncated.
		char window[161];
		uint64_t n = end - pos;
		if (n > sizeof window - 1) {
			n = sizeof window - 1;
		}
		for (uint64_t j = 0; j < n; ++j) {
			const char c = data[pos + j];
			window[j] = printable(c) ? c : (c == '\n' || c == '\t' ? ' ' : '.');
		}
		window[n] = 0;
		IOLog("yudi-crash: [%s@%llu part=%u] %s\n", tag,
		    (unsigned long long)start, part++, window);
		pos += n;
		++printed;
	}
	return printed;
}

// Enumerate the IOService plane without matching on a particular driver. A
// missing accelerator class and a missing OpenGLES/EAGL provider are different
// observations; no property mutation, driver start or MMIO access occurs.
void logGraphicsRegistry(const char *phase)
{
	constexpr unsigned kMaxRegistryNodes = 4096;
	constexpr unsigned kMaxRegistryHits = 64;
	IORegistryIterator *iterator = IORegistryIterator::iterateOver(
	    gIOServicePlane, kIORegistryIterateRecursively);
	if (!iterator) {
		IOLog("yudi-gfxreg: phase=%s iterator=null\n", phase);
		return;
	}
	unsigned visited = 0, hits = 0;
	bool valid = true, exhausted = false;
	while (visited < kMaxRegistryNodes) {
		IORegistryEntry *entry = iterator->getNextObject();
		if (!entry) {
			valid = iterator->isValid();
			exhausted = valid;
			break;
		}
		++visited;
		const char *io_class = entry->getMetaClass() ?
		    entry->getMetaClass()->getClassName() : nullptr;
		const char *name = entry->getName();
		if (!yudi_graphics::is_interesting_name(io_class) &&
		    !yudi_graphics::is_interesting_name(name)) {
			continue;
		}
		if (hits++ >= kMaxRegistryHits) {
			continue;
		}
		IORegistryEntry *parent = entry->getParentEntry(gIOServicePlane);
		const char *provider = parent ? parent->getName() : nullptr;
		IOLog("yudi-gfxreg: phase=%s id=%llu class=%s name=%s provider=%s\n",
		    phase, (unsigned long long)entry->getRegistryEntryID(),
		    io_class && io_class[0] ? io_class : "(none)",
		    name && name[0] ? name : "(none)",
		    provider && provider[0] ? provider : "(none)");
	}
	iterator->release();
	IOLog("yudi-gfxreg: phase=%s visited=%u hits=%u logged=%u valid=%d complete=%d cap=%u\n",
	    phase, visited, hits, hits < kMaxRegistryHits ? hits : kMaxRegistryHits,
	    valid ? 1 : 0, exhausted ? 1 : 0, kMaxRegistryNodes);
}

}  // namespace

extern "C" void yudi_graphics_registry_snapshot(const char *phase)
{
	logGraphicsRegistry(phase ? phase : "manual");
}

// Called by the board probe's thread (YudiDisplayProbe.cpp), gated by
// yudi-crash-log=1. Returns the number of reports printed.
extern "C" int yudi_crash_log_scan(void)
{
	vfs_context_t ctx = vfs_context_kernel();
	char *data = static_cast<char *>(IOMalloc((vm_size_t)kFileBytes));
	if (!data) {
		IOLog("yudi-crash: alloc failed\n");
		return 0;
	}
	// Which report to export; "yudi-crash-prefix=backboardd" selects the
	// backlight/SIGSEGV crash instead of SpringBoard (C145).
	char prefix[32] = "SpringBoard";
	PE_parse_boot_argn("yudi-crash-prefix", prefix, sizeof prefix);
	int printed = 0;
	for (unsigned d = 0; d < sizeof kDirs / sizeof kDirs[0]; ++d) {
		vnode_t dvp = NULLVP;
		const errno_t err = vnode_lookup(kDirs[d], 0, &dvp, ctx);
		if (err) {
			IOLog("yudi-crash: dir=%s err=%d\n", kDirs[d], (int)err);
			continue;
		}
		if (vnode_vtype(dvp) != VDIR) {
			IOLog("yudi-crash: dir=%s not a directory type=%d\n", kDirs[d], (int)vnode_vtype(dvp));
			vnode_put(dvp);
			continue;
		}
		ReportPicks picks;
		char names[512];
		uint32_t seen = 0;
		const errno_t lerr = listPick(dvp, prefix, &picks,
		    names, sizeof names, &seen);
		vnode_put(dvp);
		IOLog("yudi-crash: dir=%s entries=%u prefix=%s pick=%s target=%s any=%s err=%d names=%s\n",
		    kDirs[d], seen, prefix, picks.preferred[0] ? picks.preferred : "(none)",
		    picks.target[0] ? picks.target : "(none)",
		    picks.any[0] ? picks.any : "(none)", (int)lerr,
		    names[0] ? names : "(none)");
		if (lerr || !picks.any[0]) {
			continue;
		}
		for (unsigned stage = 0; stage < 3; ++stage) {
			const char *selected = yudi_crash::select_report(
			    picks.preferred, picks.target, picks.any, stage);
			if (!selected) {
				continue;
			}
			const bool isTarget = strcmp(selected, picks.target) == 0;
			const bool isPreferred = strcmp(selected, picks.preferred) == 0;
			char path[256];
			snprintf(path, sizeof path, "%s/%s", kDirs[d], selected);
			uint64_t size = 0;
			const int rd = readReport(path, data, &size);
			IOLog("yudi-crash: file=%s class=%s size=%llu read=%d\n", path,
			    isPreferred ? "preferred" : (isTarget ? "iconservicesagent" : "any"),
			    (unsigned long long)size, rd);
			const char *lastPath = isPreferred ? exportedPath :
			    (isTarget ? exportedTargetPath : exportedAnyPath);
			const uint64_t lastSize = isPreferred ? exportedSize :
			    (isTarget ? exportedTargetSize : exportedAnySize);
			if (rd > 0 && yudi_crash::unchanged_report(
			    path, size, lastPath, lastSize)) {
				IOLog("yudi-crash: %s same report already exported; next candidate\n",
				    selected);
				continue;
			}
			if (rd <= 0) {
				continue;
			}
			unsigned windows = 0;
			for (unsigned k = 0; k < sizeof kKeys / sizeof kKeys[0]; ++k) {
				windows = scanKey(kKeys[k], data, (uint64_t)rd, windows);
			}
			const uint64_t length = (uint64_t)rd;
			const uint64_t triggered = yudi_crash::find_triggered_thread(data, length);
			if (triggered != yudi_crash::kJsonNotFound) {
				windows = logJsonRange("triggered thread", data, length,
				    triggered, 1920, windows);
				const uint64_t images = yudi_crash::find_json_key(
				    data, length, "\"usedImages\"", triggered + 1);
				if (images != yudi_crash::kJsonNotFound) {
					windows = logJsonRange("usedImages", data, length,
					    images, 4096, windows);
				}
			} else {
				IOLog("yudi-crash: no triggered=true within first %d bytes\n", rd);
			}
			IOLog("yudi-crash: file=%s windows=%u printed=1\n", selected, windows);
			// Remember all categories matching this file. The newest target is
			// often also the newest any-process report; updating only one slot
			// would export the same file again on the next scan.
			if (strcmp(selected, picks.preferred) == 0) {
				strlcpy(exportedPath, path, sizeof(exportedPath));
				exportedSize = size;
			}
			if (strcmp(selected, picks.target) == 0) {
				strlcpy(exportedTargetPath, path, sizeof(exportedTargetPath));
				exportedTargetSize = size;
			}
			if (strcmp(selected, picks.any) == 0) {
				strlcpy(exportedAnyPath, path, sizeof(exportedAnyPath));
				exportedAnySize = size;
			}
			++printed;
		}
		if (printed) {
			break;
		}
	}
	IOFree(data, (vm_size_t)kFileBytes);
	return printed;
}
