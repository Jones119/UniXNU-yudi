#!/bin/bash
# Build Darwin 24.6.0 (xnu-11417.140.69) DEVELOPMENT_ARM64_YUDI on Linux.
# Keeps the sealed 17.7.11 (21H461) output tree and scripts/dev/build-all.sh untouched.
#
# Usage: scripts/dev/build-xnu-18.sh [prepare|installhdrs|all]
set -euo pipefail

DEV=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
WORK=$(cd "$DEV/../.." && pwd)
OUT=${UNIXNU_OUT:-$WORK/out}/yudi/ipados-18.7.10-22H374
XNU_FEED=${UNIXNU_OUT:-$WORK/out}/feeds/xnu-198600e5
EXPECTED_REV="43a90889846e00bfb5cf1d255cdc0a701a1e05a4"

SRCROOT=$OUT/xnu-d24-port
OBJROOT=$OUT/xnu-obj-ios/obj
SYMROOT=$OUT/xnu-obj-ios/sym
DSTROOT=$OUT/xnu-obj-ios/dst
SHIMS=$OUT/shims
FAKEROOT=$OUT/fakeroot
TOOLCHAIN=${UNIXNU_TOOLCHAIN:-/opt/unixnu-linux}
CLT_PREFIX=$TOOLCHAIN/CommandLineTools/usr
XCTOOLCHAIN_PREFIX=$TOOLCHAIN/XcodeDefault.xctoolchain/usr

step=${1:-all}
jobs=${JOBS:-$(nproc)}

prepare_tree() {
	mkdir -p "$OUT" "$SHIMS" "$OBJROOT" "$SYMROOT" "$DSTROOT"
	if [ ! -d "$SRCROOT/.git" ]; then
		git clone --quiet --shared "$XNU_FEED" "$SRCROOT"
	fi
	git -C "$SRCROOT" reset --hard "$EXPECTED_REV" >/dev/null
	git -C "$SRCROOT" clean -fdq
	while IFS= read -r line; do
		e=$(echo "$line" | sed 's/#.*//' | xargs)
		[ -z "$e" ] && continue
		git -C "$SRCROOT" apply "$DEV/patches/xnu-darwin24/$e"
	done <"$DEV/patches/xnu-darwin24/series"

	cat >"$SHIMS/sysctl" <<'SH'
#!/bin/sh
case "$*" in
  *hw.physicalcpu*) echo 8 ;;
  *hw.logicalcpu*)  echo 16 ;;
  *hw.memsize*)     echo 34359738368 ;;
  *)                echo 0 ;;
esac
SH
	cat >"$SHIMS/sw_vers" <<'SH'
#!/bin/sh
case "$*" in
  *-productVersion*) echo 15.0 ;;
  *-buildVersion*)   echo 24A335 ;;
  *)                 echo macOS ;;
esac
SH
	chmod +x "$SHIMS/sysctl" "$SHIMS/sw_vers"
}

run_make() {
	local target=$1
	export UNIXNU_TOOLCHAIN=$TOOLCHAIN
	export CLT_PREFIX=$CLT_PREFIX
	export XCTOOLCHAIN_PREFIX=$XCTOOLCHAIN_PREFIX
	export XNU_TOOLCHAIN_BIN="$CLT_PREFIX/bin $XCTOOLCHAIN_PREFIX/bin"
	export PATH="$SHIMS:$CLT_PREFIX/bin:$TOOLCHAIN/bin:$PATH"
	export LC_ALL=C
	export UNIXNU_SDKROOT=$FAKEROOT
	export UNIXNU_SDK_VERSION=18.0
	export DARWIN_TRIPLE=arm64-apple-ios18.0
	export CROSS_EXTRA_FLAGS="-mllvm -disable-atexit-based-global-dtor-lowering"
	unset SDKROOT CCC_OVERRIDE_OPTIONS
	export KERNEL_SDKROOT=$FAKEROOT

	make -C "$SRCROOT" \
		ARCH_CONFIGS=ARM64 \
		MACHINE_CONFIGS=YUDI \
		KERNEL_CONFIGS=DEVELOPMENT \
		ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64 \
		RC_DARWIN_KERNEL_VERSION=24.6.0 \
		RC_ProjectSourceVersion=11417.140.69 \
		MAKEJOBS="-j$jobs" \
		SDKROOT=iphoneos \
		PLATFORM=iPhoneOS \
		HOST_SDKROOT=/ \
		HOST_SDKROOT_RESOLVED=/ \
		HOST_CC="$CLT_PREFIX/bin/xnu-host-cc" \
		MIGCOM="$CLT_PREFIX/libexec/migcom" \
		HOST_COMPAT_CFLAGS="" \
		HOST_COMPAT_LIBS="" \
		KERNEL_SDKROOT="$FAKEROOT" \
		OBJROOT="$OBJROOT" \
		SYMROOT="$SYMROOT" \
		DSTROOT="$DSTROOT" \
		BUILD_LTO=0 \
		BUILD_WERROR=0 \
		VERBOSE=NO \
		"$target" \
		2>&1 | tee "$OUT/xnu-d24-ios-$target.log"
}

case "$step" in
	prepare)
		prepare_tree
		echo "Prepared $SRCROOT with patches/xnu-darwin24/series"
		;;
	installhdrs)
		run_make installhdrs
		;;
	all)
		run_make all
		;;
	*)
		echo "usage: $0 [prepare|installhdrs|all]" >&2
		exit 2
		;;
esac
