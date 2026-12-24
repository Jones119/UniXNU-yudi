#!/bin/bash
# Isolated iPadOS 18.7.10 (22H374) build entrypoint for yudi.
# Leaves scripts/dev/build-all.sh and the sealed 17.7.11 (21H461) output untouched.
#
# Usage: scripts/dev/build-all-18.sh [check|tree|kernel]
#
# Environment overrides:
#   UNIXNU_OUT            output root (default <work>/out)
#   UNIXNU_UNIQUE_CHIP_ID ADT platform seed (default this board's cpuid)
#   JOBS                  build parallelism (default nproc)
set -euo pipefail

DEV=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
WORK=$(cd "$DEV/../.." && pwd)
OUT=${UNIXNU_OUT:-$WORK/out}
OS_PROFILE="ipados-18.7.10-22H374"
T=$OUT/yudi/$OS_PROFILE/yudi
UNIXNU=${UNIXNU:-$WORK/UniXNU-Yudi/UniXNU/unixnu}
IPSW_DIR=$OUT/ipsw/22H374
XNU_FEED=$OUT/feeds/xnu-198600e5
EXPECTED_XNU_REV="43a90889846e00bfb5cf1d255cdc0a701a1e05a4"

step=${1:-check}
jobs=${JOBS:-$(nproc)}
cd "$DEV"

export UNIXNU_OUT=$OUT
export XNU_DT_PANIC_REGION=1
export UNIXNU_UNIQUE_CHIP_ID=${UNIXNU_UNIQUE_CHIP_ID:-0x0000043b20e174e9}

check_inputs() {
	echo "== yudi 22H374 isolated root: $T"
	echo "== IPSW cache: $IPSW_DIR"
	if [ ! -f "$DEV/os-profiles/$OS_PROFILE/profile.toml" ]; then
		echo "missing os-profiles/$OS_PROFILE/profile.toml" >&2
		exit 1
	fi
	if [ ! -f "$DEV/configs/yudi-ipados18-adt.toml" ]; then
		echo "missing configs/yudi-ipados18-adt.toml" >&2
		exit 1
	fi
	if [ -d "$XNU_FEED/.git" ]; then
		xnu_rev=$(git -C "$XNU_FEED" rev-parse HEAD)
		echo "== XNU feed rev: $xnu_rev"
		if [ "$xnu_rev" != "$EXPECTED_XNU_REV" ]; then
			echo "warning: expected $EXPECTED_XNU_REV (xnu-11417.140.69)" >&2
		fi
	else
		echo "warning: XNU feed missing at $XNU_FEED" >&2
	fi
	for f in \
		kernelcache.decompressed \
		DeviceTree.j171ap.im4p \
		094-32804-038.dmg.aea.trustcache \
		094-33089-038.dmg.aea.trustcache \
		094-32850-038.dmg.trustcache; do
		if [ ! -s "$IPSW_DIR/$f" ]; then
			echo "missing 22H374 IPSW input: $IPSW_DIR/$f" >&2
		fi
	done
}

case "$step" in
	check)
		check_inputs
		python3 "$UNIXNU" status --json -D "$DEV" --os "$OS_PROFILE" --out "$OUT" >/dev/null
		echo "unixnu status ok ($OS_PROFILE)"
		;;
	tree)
		check_inputs
		python3 "$UNIXNU" tree -D "$DEV" --os "$OS_PROFILE" --out "$OUT"
		;;
	kernel)
		check_inputs
		mkdir -p "$T"
		echo "== running darwin24 kernel build (--skip-prelink)"
		python3 "$UNIXNU" kernel -D "$DEV" --os "$OS_PROFILE" --out "$OUT" --skip-prelink \
			2>&1 | tee "$T/kernel-build.log"
		;;
	*)
		echo "usage: $0 [check|tree|kernel]" >&2
		exit 2
		;;
esac
