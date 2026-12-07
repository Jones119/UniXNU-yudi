#!/bin/bash
# Build the yudi kernel, payload/boot.img and vendor_boot from this checkout.
# Usage: scripts/dev/build-all.sh [all|kernel|payload|vb]
#
# Native Linux host. Everything is derived from this script's location, so the
# tree can be moved; override when the layout differs:
#   UNIXNU_OUT            unixnu output root (default <work>/out beside this repo)
#   UNIXNU_SRC_OVERRIDE   staged sources (default /var/tmp/src-staging when present)
#   UNIXNU_UNIQUE_CHIP_ID ADT platform seed (default this board's cpuid)
#   JOBS                  build parallelism (default nproc)
set -euo pipefail

DEV=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
WORK=$(cd "$DEV/../.." && pwd)
OUT=${UNIXNU_OUT:-$WORK/out}
T=$OUT/yudi/ipados-17.7.11-21H461/yudi
UNIXNU=${UNIXNU:-$WORK/UniXNU-Yudi/UniXNU/unixnu}

step=${1:-all}
jobs=${JOBS:-$(nproc)}
cd "$DEV"
PREFLIGHT_ARGS=(--require-kernel)
if [ "$step" = kernel ]; then
	PREFLIGHT_ARGS=(--skip-seed)
fi
if [ "${SKIP_YUDI_PREFLIGHT:-0}" != 1 ]; then
	python3 "$DEV/scripts/check-yudi.py" --out "$OUT" ${PREFLIGHT_ARGS[@]+"${PREFLIGHT_ARGS[@]}"}
fi
export UNIXNU_OUT=$OUT
export XNU_DT_PANIC_REGION=1
export UNIXNU_UNIQUE_CHIP_ID=${UNIXNU_UNIQUE_CHIP_ID:-0x0000043b20e174e9}
if [ -z "${UNIXNU_SRC_OVERRIDE:-}" ] && [ -d /var/tmp/src-staging ]; then
	export UNIXNU_SRC_OVERRIDE=/var/tmp/src-staging
fi

# Opt in only on a Mac: --skip-setup needs hdiutil. The default preserves the
# original Data seed and the existing persistent-store identity.
SKIP_SETUP=${SKIP_SETUP:-0}
SKIP_SETUP_ARGS=()
if [ "$SKIP_SETUP" = 1 ]; then
	SKIP_SETUP_ARGS=(--skip-setup)
elif [ "$SKIP_SETUP" != 0 ]; then
	echo "SKIP_SETUP must be 0 or 1" >&2
	exit 2
fi
# Original IPSW trust caches, bundled module 0 = static and module 1 = SystemOS
# cryptex (bundle-ipsw-trust.py). AMFI consults these CDHashes when dyld registers
# the shared cache; without them the adhoc-signed cache is refused (C53).
TRUST=$WORK/UniXNU-Yudi/UniXNU/build/original-static-system-trust/original-static-system.bundle

# C29/C30: the generated xnu build tree bakes its source path into Makefiles and
# .o.json files. The WSL build used /var/tmp/unixnu-out; after the move those
# paths point at a directory that no longer exists, and make then either fails
# on missing prerequisites or keeps objects built against another source tree.
if [ -d "$T/tree/build/xnu" ]; then
	stale=$(grep -rh --include=Makefile -m1 '^SOURCE_DIR=' "$T/tree/build/xnu" 2>/dev/null |
		sed 's/^SOURCE_DIR=//' | sort -u | grep -v "^$T/tree/.cache/xnu-work$" || true)
	if [ -n "$stale" ]; then
		echo "warning: tree/build/xnu was generated for another source dir:" >&2
		echo "$stale" | sed 's/^/  /' >&2
		echo "  rm -rf $T/tree/build/xnu   # regenerate it (full kernel rebuild, C30)" >&2
	fi
fi

run_logged() {
	local name=$1
	shift
	mkdir -p "$DEV/logs"
	"$@" >"$DEV/logs/$name.log" 2>&1
}

if [ "$step" = all ] || [ "$step" = kernel ]; then
	mkdir -p "$DEV/logs"
	# Keep the whole log and the real exit status: the old "| tail -n 30" swallowed
	# failures and left the previous kernel.macho in place (C65).
	set +e
	python3 "$UNIXNU" build kernel -D . --os 17 --uefi ../uefi-yudi --out "$OUT" -j "$jobs" \
		2>&1 | tee "$DEV/logs/kernel.log" | tail -n 30
	rc=${PIPESTATUS[0]}
	set -e
	if [ "$rc" -ne 0 ]; then
		echo "kernel build failed (rc=$rc); full log: $DEV/logs/kernel.log" >&2
		exit "$rc"
	fi
	errors=$(grep -c "^error:" "$DEV/logs/kernel.log" || true)
	echo "kernel log errors: $errors"
	sha256sum "$T/kernel/kernel.macho"
	if [ "$errors" -ne 0 ]; then
		echo "kernel build reported $errors error line(s); check $DEV/logs/kernel.log" >&2
		exit 1
	fi
	if [ ! -s "$T/kernel/kernel.macho" ]; then
		echo "kernel build returned success but $T/kernel/kernel.macho is missing/empty" >&2
		exit 1
	fi
fi
if [ "$step" = all ] || [ "$step" = payload ]; then
	run_logged payload python3 "$UNIXNU" build payload -D . --os 17 --uefi ../uefi-yudi --out "$OUT" --trust-cache "$TRUST" \
		--data-ramdisk "$DEV/.cache/seed/owner-data-100g.dbr" ${SKIP_SETUP_ARGS[@]+"${SKIP_SETUP_ARGS[@]}"}
	tail -n 6 "$DEV/logs/payload.log"
	run_logged bootimg python3 "$UNIXNU" bootimg -D . --os 17 --uefi ../uefi-yudi --out "$OUT" --dtb ../uefi-yudi/Resources/DTBs/yudi.dtb
	tail -n 4 "$DEV/logs/bootimg.log"
fi
if [ "$step" = all ] || [ "$step" = vb ]; then
	run_logged bootimg-empty python3 "$UNIXNU" bootimg -D . --os 17 --uefi ../uefi-yudi --out "$OUT" --dtb ../uefi-yudi/Resources/DTBs/yudi.dtb --ramdisk none
	tail -n 4 "$DEV/logs/bootimg-empty.log"
	run_logged vendor-boot python3 "$UNIXNU" vendor_boot -D . --os 17 --uefi ../uefi-yudi --out "$OUT" \
		--stock "$DEV/.cache/firmware/yudi-stock/images/vendor_boot.img" \
		--ramdisk "$T/payload/payload.img" --ramdisk-addr 0x03000000 -o "$T/vendor_boot/vendor_boot.img"
	tail -n 8 "$DEV/logs/vendor-boot.log"
fi
ls -l "$T/boot/boot.img" "$T/vendor_boot/vendor_boot.img"
sha256sum "$T/boot/boot.img" "$T/vendor_boot/vendor_boot.img"
