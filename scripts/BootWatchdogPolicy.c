// SPDX-License-Identifier: MIT
// Adapted from the yudi-form BootWatchdogPolicy.c that ships with the
// UniXNU admin reference tree. The text below is unchanged in behaviour; the
// only local addition is the non-fatal call site in
// patches/xnu/yudi-persistent-log.patch.
//
// Bring-up watchdog policy: an unavailable hardware watchdog backend means
// watchdogd has nothing to pet and exits, which the kernel's critical-exit
// check turns into a panic. Runs after the writable Data mount and before the
// unchanged launchd exec; writes the launchd overlay that disables only that
// job. This is the yudi form of the sheng BootWatchdogPolicy.c: the job list,
// setup reset and board built-in arguments stay out of it.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/proc.h>
#include <sys/sysproto.h>
#include <sys/fcntl.h>
#include <sys/stat.h>
#include <pexpert/pexpert.h>

static const char policy[] =
 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
 "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
 "<plist version=\"1.0\"><dict><key>com.apple.watchdogd</key><true/></dict></plist>\n";

volatile int sheng_watchdog_policy_status = -1;

int sheng_boot_watchdog_policy(void *process, uint64_t scratch)
{
 proc_t p = process;
 int enabled = 0, error = 0, fd = -1;
 int32_t result = 0;
 PE_parse_boot_argn("disable-watchdogd", &enabled, sizeof(enabled));
 if (enabled != 1) return 0;
 const char *directory = "/private/var/db/com.apple.xpc.launchd";
 const char *path = "/private/var/db/com.apple.xpc.launchd/disabled.plist";
 if ((error = copyout(directory, scratch, strlen(directory) + 1))) goto done;
 struct mkdir_args md = {.path = scratch, .mode = 0755};
 error = mkdir(p, &md, &result);
 if (error && error != EEXIST) goto done;
 if ((error = copyout(path, scratch, strlen(path) + 1))) goto done;
 // The previous boot's file is rewritten in place: the policy must follow the
 // boot arguments. Symlinks are refused and the fstat check below insists on a
 // root-owned regular file.
 struct open_args op = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, .mode = 0644};
 if ((error = open(p, &op, &result))) goto done;
 fd = result;
 // The scratch page keeps the cache-mount environment slots at +0x400, so the
 // policy goes out through the 0x200 bytes at +0x200.
 for (size_t sent = 0, total = strlen(policy); sent < total;) {
  size_t piece = total - sent < 0x1f0 ? total - sent : 0x1f0;
  if ((error = copyout(policy + sent, scratch + 0x200, piece))) goto done;
  struct write_args wr = {.fd = fd, .cbuf = scratch + 0x200, .nbyte = piece};
  user_ssize_t written = 0;
  if ((error = write(p, &wr, &written))) goto done;
  if (written != (user_ssize_t)piece) { error = EIO; goto done; }
  sent += piece;
 }
 struct fchown_args owner = {.fd = fd, .uid = 0, .gid = 0};
 if ((error = fchown(p, &owner, &result))) goto done;
 struct fchmod_args mode = {.fd = fd, .mode = 0644};
 if ((error = fchmod(p, &mode, &result))) goto done;
 struct fsync_args sync = {.fd = fd};
 if ((error = fsync(p, &sync, &result))) goto done;
 // Preserve the cache-mount environment slots at +0x400, +0x500, +0x600.
 struct fstat64_args sa = {.fd = fd, .ub = scratch + 0x800};
 struct stat64 st = {0};
 if ((error = sys_fstat64(p, &sa, &result)) || (error = copyin(sa.ub, &st, sizeof(st)))) goto done;
 if (st.st_uid != 0 || st.st_gid != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0777) != 0644 ||
     st.st_size != (off_t)(strlen(policy))) error = EINVAL;
 done:
 if (fd >= 0) {
  struct close_args cl = {.fd = fd};
  int e = sys_close(p, &cl, &result);
  if (!error) error = e;
 }
 // A real empty migration marker selects the qualified modern override loader.
 if (!error) {
  const char *marker = "/private/var/db/com.apple.xpc.launchd/disabled.migrated";
  error = copyout(marker, scratch, strlen(marker) + 1);
  if (!error) {
   struct open_args mark = {.path = scratch, .flags = O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, .mode = 0644};
   error = open(p, &mark, &result);
   if (!error) {
    struct close_args cl = {.fd = result};
    error = sys_close(p, &cl, &result);
   } else if (error == EEXIST) {
    error = 0;
   }
  }
 }
 sheng_watchdog_policy_status = error;
 printf("yudi bring-up watchdogd launch policy: %d (hardware watchdog not implemented)\n", error);
 return error;
}
