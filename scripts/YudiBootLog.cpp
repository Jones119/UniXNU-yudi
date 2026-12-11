// SPDX-License-Identifier: MIT
// Board persistent boot log for yudi.
//
// The ShengUfs driver owns the only writable region this bring-up has: the last
// 32 MiB of userdata, opened with the boot argument log=1 (see
// native_ufs_log_open in drivers/ShengUfs). This file is the consumer the
// driver expects: it snapshots XNU's kernel message ring into that window so a
// failed boot can be read back through the recovery image's root adbd instead
// of being photographed.
//
// Layout, identical to the reference port so one reader decodes both:
//   block 0      YudiLogHeader (magic YUDILOG1)
//   block 1..N   the message ring, at its own offsets
//
// Checkpoints: once before launchd runs, every five seconds while userland
// lives, and from the panic path, where the driver stops waiting on its host
// lock because the holder may be a halted CPU.
#include <IOKit/IOLib.h>
#include <kern/debug.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <sys/msgbuf.h>
#include <sys/types.h>
#include "YudiLogConfig.h"

namespace {
struct yudi_log_config gYudiLogConfig;
bool gYudiLogConfigReady;

void yudi_log_config_init(void)
{
	if (gYudiLogConfigReady) {
		return;
	}
	yudi_log_config_default(&gYudiLogConfig);
	char value[32] = {};
	if (PE_parse_boot_arg_str("yudi-log", value, sizeof(value))) {
		if (!yudi_log_parse(value, &gYudiLogConfig)) {
			yudi_log_config_default(&gYudiLogConfig);
			IOLog("yudi-log: invalid yudi-log=%s; using level 1\n", value);
		}
	}
	gYudiLogConfigReady = true;
}
}

extern "C" int yudi_log_enabled(unsigned module, unsigned level)
{
	if (!gYudiLogConfigReady) {
		yudi_log_config_init();
	}
	return yudi_log_enabled(&gYudiLogConfig, module, level) ? 1 : 0;
}

extern "C" {
// Declared here: <sys/time.h> only exposes it under BSD_KERNEL_PRIVATE.
time_t boottime_sec(void);
// ShengUfs log window. Weak so a build without the driver still links; the
// log=1 boot argument is what the driver itself checks.
int native_ufs_log_open(uint64_t *firstLba, uint64_t *blocks,
    const char **why) __attribute__((weak_import));
int native_ufs_log_write(uint64_t relative, uint32_t blocks,
    const void *source) __attribute__((weak_import));
int native_ufs_log_sync(void) __attribute__((weak_import));
int native_ufs_log_panic(void) __attribute__((weak_import));
// Declared here as well: <sys/msgbuf.h> only exposes it under XNU_KERNEL_PRIVATE.
extern struct msgbuf *msgbufp;
// Continuous, non-wrapping kernel stream maintained by log_putc_locked().
// Provided by yudi-log-byte-count.patch. It preserves early bytes even before
// the UFS log window is ready and is independent of the 1 MiB console ring.
extern uint64_t yudi_log_produced_bytes;
extern uint8_t yudi_log_stream_buffer[32 * 1024 * 1024];
// The per-boot identity IOPMrootDomain publishes (kern.bootsessionuuid).
extern char bootsessionuuid_string[37];
// NativeRamBlock weak-imports the kernel helper that releases loader pages
// (payload-addon-release.patch). This kernel does not carry that patch, and a
// static kernel link cannot leave a weak import unresolved, so provide it:
// returning false keeps the loader's Data seed pages instead of freeing them.
bool ml_static_mfree_prepare(vm_offset_t, vm_size_t);
bool ml_static_mfree_prepare(vm_offset_t, vm_size_t)
{
	return false;
}
}

// One 4 KiB header block followed by the ring. The header is written last, so
// a half-written data area leaves the previous record valid.
struct YudiLogHeader {
	char magic[8];
	uint32_t version;
	uint32_t headerBytes;
	uint32_t dataBytes;
	uint32_t msgBufx;
	uint32_t msgBufr;
	uint32_t msgSize;
	uint32_t sequence;
	uint32_t crc32;
	uint32_t blockSize;
	uint64_t logLba;
	uint64_t dataLba;
	uint64_t userdataFirst;
	uint64_t caller;
	char reason[24];
	char panic[192];
	// Version 2 identity and write status, after the v1 prefix so the reader
	// can decode both layouts.
	uint32_t flags;
	uint32_t windowBlocks;
	uint64_t bootSeconds;
	char session[40];
	uint8_t reserved[4096 - 292 - 4 - 4 - 8 - 40];
} __attribute__((packed));
static_assert(sizeof(YudiLogHeader) == 4096, "one log header block");

enum {
	kYudiLogDataComplete = 1,   // crc32 covers the whole ring
	kYudiLogPanicRecord = 2,    // written from the panic path
	kYudiLogSnapshotRecord = 4, // the one-shot pre-init snapshot, not the mirror
};

// The pre-init flush (load_init_program, before launchd) is the only record of
// the IOKit start-up lines: the display provider, IOSurface and UFS all log
// before it, and the 128 KiB ring wraps them out within minutes. The periodic
// mirror only uses blocks 0..33 of the 32 MiB window, so a fixed offset far
// above it keeps that record for the whole boot.
static constexpr uint32_t kYudiLogSnapshotBlock = 4096;

// Version 3: a monotonic byte stream starting at block 1. Unlike the v2 ring
// snapshot, later flushes append previously unseen bytes and never overwrite
// earlier output. The last 4 KiB block of the 32 MiB window is reserved for the
// stream header so a partially written data block cannot destroy its metadata.
static constexpr uint32_t kYudiLogStreamBlock = 1;
static constexpr uint32_t kYudiLogStreamHeaderBlock = 8191;
static constexpr uint32_t kYudiLogStreamCapacity = 8190 * 4096;
static constexpr uint32_t kYudiLogStreamVersion = 3;
static constexpr uint32_t kYudiLogFlagStream = 8;

struct YudiStreamHeader {
	char magic[8];                  // YUDILOGS
	uint32_t version;               // 3
	uint32_t headerBytes;           // 4096
	uint32_t sequence;              // header updates, not log bytes
	uint32_t dataBytes;             // contiguous bytes committed at stream offset 0
	uint32_t writeOffset;           // next byte to append (== dataBytes while open)
	uint32_t msgSize;
	uint32_t msgBufx;
	uint32_t ringOverruns;          // detected wraps between successful appends
	uint32_t streamDropped;         // bytes not appended because the ring wrapped
	uint32_t streamOverflow;        // bytes refused after the persistent window filled
	uint32_t flags;                 // kYudiLogFlagStream, plus panic bit
	uint64_t bootSeconds;
	uint64_t logLba;
	char session[40];
	char reason[24];
	uint8_t reserved[4096 - 132];
} __attribute__((packed));
static_assert(sizeof(YudiStreamHeader) == 4096, "one stream header block");

static bool gYudiLogOpen;
static unsigned gYudiLogOpenFailures;
static uint64_t gYudiLogFirst;
static uint32_t gYudiLogBlocks;
static uint32_t gYudiLogSequence;
static uint32_t gYudiLogMirrorPos;
static bool gYudiLogMirrorValid;
static bool gYudiLogSnapshotWritten;
static char gYudiLogPanic[192];
static unsigned gYudiLogPanicLength;
static bool gYudiLogThreadStarted;
static uint64_t gYudiLogBootSeconds;
static char gYudiLogSession[40];
static uint32_t gYudiStreamBytes;
static uint32_t gYudiStreamSequence;
static bool gYudiStreamActive;
static uint32_t gYudiStreamRingOverruns;
static uint32_t gYudiStreamDropped;
static uint32_t gYudiStreamOverflow;
static bool gYudiStreamHavePosition;
static uint8_t gYudiStreamBlock[4096];
static IOLock *gYudiStreamLock;

static void yudi_log_putc(char c)
{
	if (gYudiLogPanicLength + 1 < sizeof(gYudiLogPanic)) {
		gYudiLogPanic[gYudiLogPanicLength++] = c;
		gYudiLogPanic[gYudiLogPanicLength] = 0;
	}
}

static uint32_t yudi_log_crc32(const uint8_t *data, size_t length)
{
	uint32_t crc = 0xffffffffu;
	for (size_t index = 0; index < length; index++) {
		crc ^= data[index];
		for (unsigned bit = 0; bit < 8; bit++) {
			crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

static bool yudi_log_open(void)
{
	if (gYudiLogOpen) {
		return true;
	}
	if (!native_ufs_log_open) {
		if (gYudiLogOpenFailures++ == 0) {
			IOLog("yudi-log: driver has no log window\n");
		}
		return false;
	}
	uint64_t first = 0;
	uint64_t blocks = 0;
	const char *why = "";
	if (!native_ufs_log_open(&first, &blocks, &why) || !blocks) {
		// UFS root layout and the host can become ready after the first pre-init
		// attempt. Retry from the periodic/SPI checkpoints instead of latching a
		// temporary "no root layout" failure for the rest of this boot.
		if (gYudiLogOpenFailures++ < 3) {
			IOLog("yudi-log: window not ready (%s), retry=%u\n",
			    why ? why : "?", gYudiLogOpenFailures);
		}
		return false;
	}
	gYudiLogOpenFailures = 0;
	gYudiLogFirst = first;
	gYudiLogBlocks = static_cast<uint32_t>(blocks);
	gYudiLogOpen = true;
	// Per-boot identity for the evidence directory and the freshness check.
	gYudiLogBootSeconds = static_cast<uint64_t>(boottime_sec());
	if (bootsessionuuid_string[0]) {
		snprintf(gYudiLogSession, sizeof(gYudiLogSession), "%s", bootsessionuuid_string);
	}
	IOLog("yudi-log: window lba=%llu blocks=%u boot=%s\n", first, gYudiLogBlocks,
	    gYudiLogSession[0] ? gYudiLogSession : "(no session uuid)");
	return true;
}

static uint32_t
yudi_stream_append(const uint8_t *message, uint32_t size, uint32_t bufx,
    const char *reason, bool panic)
{
	if (!message || !size || size < 4096 || panic) {
		return 0;
	}
	if (!gYudiStreamLock) {
		gYudiStreamLock = IOLockAlloc();
	}
	if (!gYudiStreamLock) {
		return 0;
	}
	IOLockLock(gYudiStreamLock);
	// yudi_log_produced_bytes is incremented in log_putc_locked(). The delta
	// distinguishes one ring wrap from several and counts bytes lost before a
	// flush instead of inferring them from the two small ring pointers.
	const uint64_t produced = yudi_log_produced_bytes;
	const uint32_t available = produced > kYudiLogStreamCapacity ?
	    kYudiLogStreamCapacity : static_cast<uint32_t>(produced);
	const uint32_t start = gYudiStreamHavePosition ? gYudiStreamBytes : 0;
	const uint32_t count = available > start ? available - start : 0;
	gYudiStreamDropped = produced > kYudiLogStreamCapacity ?
	    static_cast<uint32_t>(produced - kYudiLogStreamCapacity) : 0;
	uint32_t written = 0;
	while (written < count) {
		const uint32_t at = start + written;
		uint32_t take = count - written;
		if (at + take > kYudiLogStreamCapacity) {
			take = kYudiLogStreamCapacity - at;
		}
		const uint32_t remaining = kYudiLogStreamCapacity - gYudiStreamBytes;
		if (!remaining) {
			gYudiStreamOverflow += count - written;
			break;
		}
		if (take > remaining) {
			take = remaining;
		}
		const uint32_t byteOffset = gYudiStreamBytes % 4096;
		const uint32_t block = kYudiLogStreamBlock + gYudiStreamBytes / 4096;
		if (byteOffset == 0) {
			memset(gYudiStreamBlock, 0, sizeof(gYudiStreamBlock));
		}
		const uint32_t copied = take < 4096 - byteOffset ? take : 4096 - byteOffset;
		for (uint32_t i = 0; i < copied; ++i) {
			gYudiStreamBlock[byteOffset + i] = yudi_log_stream_buffer[at + i];
		}
		if (!native_ufs_log_write(block, 1, gYudiStreamBlock)) {
			IOLog("yudi-log: stream append failed at %u\n", gYudiStreamBytes);
			break;
		}
		gYudiStreamBytes += copied;
		written += copied;
	}

	gYudiStreamHavePosition = true;
	gYudiStreamActive = true;

	YudiStreamHeader header;
	memset(&header, 0, sizeof(header));
	memcpy(header.magic, "YUDILOGS", 8);
	header.version = kYudiLogStreamVersion;
	header.headerBytes = 4096;
	header.sequence = ++gYudiStreamSequence; // streamSequence
	header.dataBytes = gYudiStreamBytes;
	header.writeOffset = gYudiStreamBytes;
	header.msgSize = size;
	header.msgBufx = bufx;
	header.ringOverruns = gYudiStreamRingOverruns;
	header.streamDropped = gYudiStreamDropped;
	header.streamOverflow = gYudiStreamOverflow;
	header.flags = kYudiLogFlagStream | (panic ? kYudiLogPanicRecord : 0);
	header.bootSeconds = gYudiLogBootSeconds;
	header.logLba = gYudiLogFirst;
	memcpy(header.session, gYudiLogSession, sizeof(header.session));
	if (reason) {
		strlcpy(header.reason, reason, sizeof(header.reason));
	}
	(void)native_ufs_log_write(kYudiLogStreamHeaderBlock, 1, &header);
	IOLockUnlock(gYudiStreamLock);
	return written;
}

extern "C" void yudi_log_flush(const char *reason, const char *panicFormat,
    void *panicArgs, unsigned long caller)
{
	// Once the panic record is on disk, later flushes (the other CPUs keep
	// running when the platform reset stalls) must not overwrite its header:
	// block 0 is the only place that carries the panic text.
	static bool panicRecorded = false;
	if (panicRecorded) {
		return;
	}
	if (!yudi_log_open()) {
		return;
	}
	if (bootsessionuuid_string[0]) {
		snprintf(gYudiLogSession, sizeof(gYudiLogSession), "%s", bootsessionuuid_string);
	}
	gYudiLogPanic[0] = 0;
	gYudiLogPanicLength = 0;
	const bool panic = panicFormat && panicArgs;
	if (panic) {
		_doprnt(panicFormat, reinterpret_cast<va_list *>(panicArgs), yudi_log_putc, 0);
		// The panicking CPU may hold the driver's host lock; stop waiting on it
		// before the record is written.
		if (native_ufs_log_panic) {
			native_ufs_log_panic();
		}
	}

	const uint8_t *message = nullptr;
	uint32_t msgSize = 0, msgBufx = 0, msgBufr = 0;
	if (msgbufp && msgbufp->msg_bufc && msgbufp->msg_size > 0) {
		msgSize = static_cast<uint32_t>(msgbufp->msg_size);
		msgBufx = static_cast<uint32_t>(msgbufp->msg_bufx);
		msgBufr = static_cast<uint32_t>(msgbufp->msg_bufr);
		message = reinterpret_cast<const uint8_t *>(msgbufp->msg_bufc);
	}
	// Only whole blocks can be written, so the record stops at the last full
	// block of the ring (the allocator makes msg_size a page multiple anyway).
	const uint32_t writable = msgSize & ~4095u;
	if (!panic) {
		(void)yudi_stream_append(message, writable, msgBufx, reason, panic);
	}
	// The v2 header block is still updated with the current session so old
	// readers can identify this boot, but its ring-data area is unused while
	// the append stream is active.
	// The header always describes the whole ring; start/count below only select
	// the part this flush has to write.
	uint32_t dataBytes = writable;

	// Incremental flush: write only [mirrorPos, bufx) rounded to blocks, unless
	// the ring wrapped, the gap exceeds 256 KiB or this is the panic path.
	uint32_t start = 0, count = writable;
	bool partial = false;
	if (writable && !panic && gYudiLogMirrorValid && gYudiLogMirrorPos < writable && msgBufx < writable &&
	    msgBufx >= gYudiLogMirrorPos) {
		start = gYudiLogMirrorPos - gYudiLogMirrorPos % 4096u;
		uint32_t end = ((msgBufx + 4095u) / 4096u) * 4096u;
		if (end > writable) {
			end = writable;
		}
		count = end - start;
		if (count > 262144u) {
			start = 0;
			count = writable;
		}
		partial = count < writable;
	}

	YudiLogHeader header;
	memset(&header, 0, sizeof(header));
	memcpy(header.magic, "YUDILOG1", 8);
	header.version = 2;
	header.headerBytes = 4096;
	header.dataBytes = dataBytes;
	header.msgBufx = msgBufx;
	header.msgBufr = msgBufr;
	header.msgSize = msgSize;
	header.sequence = ++gYudiLogSequence;
	header.blockSize = 4096;
	header.logLba = gYudiLogFirst;
	header.dataLba = gYudiLogFirst + kYudiLogSnapshotBlock + 2048;
	header.userdataFirst = 0;
	header.caller = caller;
	// Until the data area lands, the record is marked incomplete; the final
	// header below adds kYudiLogDataComplete when the whole ring was written.
	header.flags = panic ? kYudiLogPanicRecord : 0;
	header.windowBlocks = gYudiLogBlocks;
	header.bootSeconds = gYudiLogBootSeconds;
	memcpy(header.session, gYudiLogSession, sizeof(header.session));
	if (reason) {
		snprintf(header.reason, sizeof(header.reason), "%s", reason);
	}
	snprintf(header.panic, sizeof(header.panic), "%s", gYudiLogPanic);

	if (panic) {
		// The panic text is the only record of the last gate: land it first, then
		// copy the ring and finalize the header.
		(void) native_ufs_log_write(0, 1, &header);
	}

	// One-shot pre-init snapshot: the same ring at an offset the periodic mirror
	// never writes. The data lands before the header, and the header keeps this
	// boot's session, so a half-written snapshot from another boot is rejected.
	if (!gYudiLogSnapshotWritten && message && writable && reason &&
	    strcmp(reason, "pre-init") == 0 &&
	    gYudiLogBlocks > kYudiLogSnapshotBlock + 1 + writable / 4096u) {
		YudiLogHeader snapshot = header;
		snapshot.sequence = 0;
		snapshot.logLba = gYudiLogFirst + kYudiLogSnapshotBlock;
		snapshot.dataLba = snapshot.logLba + 1;
		snapshot.flags = kYudiLogSnapshotRecord | kYudiLogDataComplete;
		snapshot.crc32 = yudi_log_crc32(message, writable);
		bool ok = true;
		for (uint32_t done = 0; ok && done < writable; ) {
			uint32_t take = writable - done;
			if (take > 8192u) {
				take = 8192u;
			}
			const uint32_t blocks = (take + 4095u) / 4096u;
			ok = native_ufs_log_write(kYudiLogSnapshotBlock + 1 + done / 4096u, blocks,
			    message + done) != 0;
			done += blocks * 4096u;
		}
		if (ok) {
			ok = native_ufs_log_write(kYudiLogSnapshotBlock, 1, &snapshot) != 0;
		}
		if (ok) {
			gYudiLogSnapshotWritten = true;
		}
		if (native_ufs_log_sync) {
			(void) native_ufs_log_sync();
		}
		IOLog("yudi-log: pre-init snapshot %s bytes=%u\n", ok ? "written" : "failed", writable);
	}

	if (count && message && !gYudiStreamActive) {
		uint32_t done = 0;
		while (done < count) {
			uint32_t take = count - done;
			if (take > 8192u) {
				take = 8192u;
			}
			const uint32_t blocks = (take + 4095u) / 4096u;
			if (!native_ufs_log_write(kYudiLogSnapshotBlock + 2048 + (start + done) / 4096u, blocks,
			    message + start + done)) {
				// A panic record must still land when the ring copy cannot
				// finish: drop the data area and keep the panic text.
				dataBytes = 0;
				partial = false;
				break;
			}
			done += take;
		}
	}

	header.dataBytes = dataBytes;
	header.crc32 = (dataBytes && !partial) ? yudi_log_crc32(message, dataBytes) : 0;
	header.flags = (panic ? kYudiLogPanicRecord : 0) |
	    ((dataBytes && !partial) ? kYudiLogDataComplete : 0);
	const bool written = native_ufs_log_write(0, 1, &header) != 0;
	if (written && dataBytes) {
		gYudiLogMirrorPos = msgBufx;
		gYudiLogMirrorValid = true;
	}
	if (written && native_ufs_log_sync) {
		(void) native_ufs_log_sync();
	}
	if (panic) {
		IOLog("yudi-log: panic record %s data=%u\n", written ? "written" : "failed", dataBytes);
		// Keep the record even when the write failed: a later flush has no
		// panic text and would only replace it with an empty header.
		panicRecorded = true;
	}
}

// Blocking variant for a process-exit checkpoint: the checkpoints are
// synchronous, so there is nothing extra to wait for.
extern "C" void yudi_log_flush_wait(const char *reason)
{
	yudi_log_flush(reason, nullptr, nullptr, 0);
}

static void yudi_log_thread(void *, wait_result_t)
{
	for (;;) {
		// The display probe can start this before load_init_program. Take the
		// first checkpoint immediately so an early stall leaves a fresh record.
		yudi_log_flush("early", nullptr, nullptr, 0);
		IOSleep(5000);
	}
}

// Called once before launchd runs: the first flush carries the whole boot log,
// then the periodic thread keeps the window current while userland lives.
extern "C" void yudi_log_start(void)
{
	if (gYudiLogThreadStarted) {
		return;
	}
	// Start the periodic loop even if UFS is not ready yet: every flush retries
	// open, so a late root-layout/host probe no longer disables logging for good.
	yudi_log_open();
	thread_t thread = THREAD_NULL;
	const kern_return_t result = kernel_thread_start(yudi_log_thread, nullptr, &thread);
	IOLog("yudi-log: periodic thread start=0x%x\n", result);
	if (result == KERN_SUCCESS) {
		gYudiLogThreadStarted = true;
		thread_deallocate(thread);
	}
}
