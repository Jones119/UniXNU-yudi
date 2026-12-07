// SPDX-License-Identifier: MIT
// Persistent Data marker for the yudi bring-up (Stage 6 / task 5.5).
//
// Data is the RamBlock disk: the packed seed is the base and every changed page is
// written through to the ShengUfs store in userdata when data-persist=2 is set. This
// file proves the user-visible half of that path: it creates a marker file on the
// mounted Data volume (/private/var), reads the marker an earlier boot wrote, and
// writes the next sequence number. Two boots therefore show "read seq=N" followed by
// "wrote seq=N+1" from the same file, with no userspace helper involved.
//
// The file is opened with the kernel VFS context. Data is mounted by launchd (init)
// around 163 s, so the probe runs 60 s after the display provider starts (~213 s),
// after the mount and the first launchd boot tasks.
#define BSD_KERNEL_PRIVATE 1
#include <IOKit/IOLib.h>
#include <libkern/libkern.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/namei.h>
#include <sys/vnode.h>
#include <string.h>

extern "C" char bootsessionuuid_string[37];
// vnode_internal.h declares these without C linkage, which a C++ translation unit would
// mangle; the kernel exports the C symbols.
extern "C" int vn_open(struct nameidata *, int, int);
extern "C" volatile uint32_t native_data_persist_state, native_data_persist_header;
extern "C" volatile uint64_t native_data_persist_present, native_data_persist_writes;
// E6: the ShengUfs store window (NativeUfs.cpp); read-only benchmark below.
extern "C" int native_ufs_store_read(uint64_t rel, uint32_t blocks, void *dst);
extern "C" uint64_t native_ufs_store_lba(void);

namespace {

constexpr const char *kPath = "/private/var/mobile/yudi-persist.txt";
constexpr size_t kRecord = 160;
constexpr uint32_t kBenchOps = 4096;         // 4 KiB reads per queue depth
constexpr uint64_t kBenchSpanBlocks = 4096;  // random offsets live in the first 16 MiB of the store

void reportStore(const char *when)
{
	IOLog("yudi-persist: store %s state=%u header=%u present=%llu writes=%llu\n", when,
	      native_data_persist_state, native_data_persist_header,
	      native_data_persist_present, native_data_persist_writes);
}

bool readMarker(char *out, size_t size, size_t *length)
{
	vnode_t vp = NULLVP;
	if (vnode_lookup(kPath, 0, &vp, vfs_context_kernel()) != 0 || !vp) {
		return false;
	}
	IOLog("yudi-persist: read-vp id=%u io=%d use=%d\n", vnode_vid(vp),
	      vnode_iocount(vp), vnode_usecount(vp));
	int resid = 0;
	const int error = vn_rdwr(UIO_READ, vp, out, (int)(size - 1), 0, UIO_SYSSPACE, 0,
	                          kauth_cred_get(), &resid, NULL);
	vnode_put(vp);
	if (error) {
		return false;
	}
	// vn_rdwr returns an errno, not a byte count: the transferred length is the
	// residual passed back through aresid (C149).
	const size_t read = size - 1 - (size_t)resid;
	out[read] = 0;
	*length = read;
	return true;
}

bool writeMarker(const char *record)
{
	struct nameidata *nd = static_cast<struct nameidata *>(IOMallocZero(sizeof(struct nameidata)));
	if (!nd) {
		return false;
	}
	NDINIT(nd, CREATE, OP_OPEN, 0, UIO_SYSSPACE, (user_addr_t)(uintptr_t)kPath, vfs_context_kernel());
	// vn_open only takes its create branch when fmode carries O_CREAT
	// (bsd/vfs/vfs_vnops.c, "if (fmode & O_CREAT)"); CREATE alone opens an
	// existing file and returns ENOENT for a missing one (C147).
	int error = vn_open(nd, FREAD | FWRITE | O_CREAT, 0644);
	if (error) {
		IOLog("yudi-persist: vn_open error=%d\n", error);
		IOFree(nd, sizeof(struct nameidata));
		return false;
	}
	vnode_t vp = nd->ni_vp;
	IOLog("yudi-persist: open-vp id=%u io=%d use=%d\n", vnode_vid(vp),
	      vnode_iocount(vp), vnode_usecount(vp));
	char padded[kRecord];
	memset(padded, 0, sizeof(padded));
	strlcpy(padded, record, sizeof(padded));
	int resid = 0;
	const int written = vn_rdwr(UIO_WRITE, vp, padded, (int)sizeof(padded), 0, UIO_SYSSPACE, 0,
	                            kauth_cred_get(), &resid, NULL);
	IOLog("yudi-persist: preclose-vp id=%u io=%d use=%d\n", vnode_vid(vp),
	      vnode_iocount(vp), vnode_usecount(vp));
	const int closed = vnode_close(vp, FREAD | FWRITE, vfs_context_kernel());
	IOFree(nd, sizeof(struct nameidata));
	// A transient lookup must observe exactly its own io reference. A larger
	// count means the open/close pair above left an iocount behind, which is
	// what blocks vflush() on /private/var during erase.
	vnode_t check = NULLVP;
	if (vnode_lookup(kPath, 0, &check, vfs_context_kernel()) == 0 && check) {
		IOLog("yudi-persist: postclose id=%u io=%d use=%d\n", vnode_vid(check),
		      vnode_iocount(check), vnode_usecount(check));
		vnode_put(check);
	}
	if (written || resid || closed) {
		IOLog("yudi-persist: write=%d resid=%d close=%d\n", written, resid, closed);
		return false;
	}
	return true;
}

// E6: concurrent 4 KiB random reads through the ShengUfs store window. Each
// thread takes its own command slot (RootCommands.h hostSlotTake), so the
// measured throughput follows the queue depth reported by ufs-link.
struct BenchWorker {
	void *buffer;
	uint32_t ops;
	uint32_t seed;
	volatile uint32_t done;
	uint32_t failures;
};

void benchWorker(void *arg, wait_result_t)
{
	BenchWorker *worker = static_cast<BenchWorker *>(arg);
	uint32_t state = worker->seed;
	for (uint32_t i = 0; i < worker->ops; ++i) {
		state = state * 1664525u + 1013904223u;
		const uint64_t rel = state % kBenchSpanBlocks;
		if (!native_ufs_store_read(rel, 1, worker->buffer)) {
			++worker->failures;
		}
	}
	__atomic_store_n(&worker->done, 1u, __ATOMIC_RELEASE);
}

void seqWorker(void *arg, wait_result_t)
{
	BenchWorker *worker = static_cast<BenchWorker *>(arg);
	for (uint32_t i = 0; i < worker->ops; ++i) {
		if (!native_ufs_store_read(i, 1, worker->buffer)) {
			++worker->failures;
		}
	}
	__atomic_store_n(&worker->done, 1u, __ATOMIC_RELEASE);
}

// Sequential 4 KiB reads from store offset 0: the same blocks Linux `dd` reads at
// native_ufs_store_lba() for the host-side comparison.
void runSequential(uint64_t *nanoseconds, uint32_t *failures)
{
	BenchWorker worker = {};
	thread_t thread = THREAD_NULL;
	worker.buffer = IOMalloc(4096);
	worker.ops = kBenchOps;
	*nanoseconds = 0;
	*failures = 0;
	if (worker.buffer && kernel_thread_start(seqWorker, &worker, &thread) == KERN_SUCCESS) {
		const uint64_t start = mach_absolute_time();
		while (!__atomic_load_n(&worker.done, __ATOMIC_ACQUIRE)) {
			IOSleep(1);
		}
		const uint64_t ticks = mach_absolute_time() - start;
		absolutetime_to_nanoseconds(ticks, nanoseconds);
		thread_deallocate(thread);
	}
	*failures = worker.failures;
	if (worker.buffer) {
		IOFree(worker.buffer, 4096);
	}
}

void runBench(unsigned depth, uint64_t *nanoseconds, uint32_t *failures)
{
	BenchWorker workers[32];
	thread_t threads[32] = {};
	const uint32_t each = kBenchOps / depth;
	uint64_t start = 0;
	*failures = 0;
	for (unsigned i = 0; i < depth; ++i) {
		workers[i].buffer = IOMalloc(4096);
		workers[i].ops = each;
		workers[i].seed = 0x9e3779b9u * (i + 1);
		workers[i].done = 0;
		workers[i].failures = 0;
		if (!workers[i].buffer ||
		    kernel_thread_start(benchWorker, &workers[i], &threads[i]) != KERN_SUCCESS) {
			workers[i].ops = 0;
			__atomic_store_n(&workers[i].done, 1u, __ATOMIC_RELEASE);
		}
	}
	start = mach_absolute_time();
	for (unsigned i = 0; i < depth; ++i) {
		while (!__atomic_load_n(&workers[i].done, __ATOMIC_ACQUIRE)) {
			IOSleep(1);
		}
	}
	const uint64_t ticks = mach_absolute_time() - start;
	absolutetime_to_nanoseconds(ticks, nanoseconds);
	for (unsigned i = 0; i < depth; ++i) {
		*failures += workers[i].failures;
		if (threads[i]) {
			thread_deallocate(threads[i]);
		}
		if (workers[i].buffer) {
			IOFree(workers[i].buffer, 4096);
		}
	}
}

} // namespace

extern "C" void yudi_persist_check(void)
{
	char previous[kRecord] = {};
	size_t previousLength = 0;
	const bool found = readMarker(previous, sizeof(previous), &previousLength);
	unsigned sequence = 0;
	if (found) {
		const char *at = previous;
		while (at[0] && strncmp(at, "seq=", 4) != 0) {
			++at;
		}
		if (at[0]) {
			for (const char *digit = at + 4; *digit >= '0' && *digit <= '9'; ++digit) {
				sequence = sequence * 10 + (unsigned)(*digit - '0');
			}
		}
		IOLog("yudi-persist: read bytes=%u '%s'\n", (unsigned)previousLength, previous);
	} else {
		IOLog("yudi-persist: no marker (first boot with persistence)\n");
	}
	reportStore("before");
	char record[kRecord];
	snprintf(record, sizeof(record), "seq=%u boot=%s tick=%llu\n", sequence + 1,
	         bootsessionuuid_string[0] ? bootsessionuuid_string : "(none)",
	         (unsigned long long)mach_absolute_time());
	if (!writeMarker(record)) {
		IOLog("yudi-persist: write failed\n");
		return;
	}
	char check[kRecord] = {};
	size_t checkLength = 0;
	const bool replayed = readMarker(check, sizeof(check), &checkLength);
	if (replayed && strncmp(check, record, strlen(record)) == 0) {
		IOLog("yudi-persist: wrote '%s' readback=ok\n", record);
	} else if (!replayed) {
		IOLog("yudi-persist: wrote '%s' readback=lookup-failed\n", record);
	} else {
		IOLog("yudi-persist: wrote '%s' readback=failed bytes=%u first='%.*s'\n", record,
		      (unsigned)checkLength, (int)(checkLength < 32 ? checkLength : 32), check);
	}
	reportStore("after");
	unsigned bench = 0;
	if (PE_parse_boot_argn("yudi-ufs-bench", &bench, sizeof bench) && bench) {
		IOLog("yudi-ufs-bench: store lba=%llu blocks=%u span=%llu\n",
		      (unsigned long long)native_ufs_store_lba(), kBenchOps,
		      (unsigned long long)kBenchSpanBlocks);
		const unsigned depths[] = {1, 8, 32};
		for (unsigned i = 0; i < sizeof(depths) / sizeof(depths[0]); ++i) {
			uint64_t ns = 0;
			uint32_t failures = 0;
			runBench(depths[i], &ns, &failures);
			const uint64_t ops = kBenchOps;
			const uint64_t bytes = ops * 4096;
			IOLog("yudi-ufs-bench: qd=%u ops=%llu bytes=%llu ns=%llu iops=%llu mbps=%llu fail=%u\n",
			      depths[i], ops, bytes, ns,
			      ns ? ops * 1000000000ULL / ns : 0,
			      ns ? bytes * 1000000000ULL / ns / (1024 * 1024) : 0, failures);
		}
		uint64_t ns = 0;
		uint32_t failures = 0;
		runSequential(&ns, &failures);
		const uint64_t ops = kBenchOps;
		const uint64_t bytes = ops * 4096;
		IOLog("yudi-ufs-bench: seq qd=1 ops=%llu bytes=%llu ns=%llu iops=%llu mbps=%llu fail=%u\n",
		      ops, bytes, ns,
		      ns ? ops * 1000000000ULL / ns : 0,
		      ns ? bytes * 1000000000ULL / ns / (1024 * 1024) : 0, failures);
	}
}
