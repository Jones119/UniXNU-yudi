#!/bin/bash
# Boot the adb-enabled recovery image and dump the yudi persistent kernel log.
#
# This is the host half of the upstream "recovery reader" procedure
# (UniXNU docs/porting/log-capture.md):
#   boot the reader -> confirm root adb and /dev/block/by-name -> copy the
#   reserved region -> decode -> return to the bootloader and confirm it.
#
# Native Linux host: the tablet is reached directly through the udev rules in
# /etc/udev/rules.d/51-android-yudi.rules, so neither fastboot nor adb needs
# sudo and the usbipd/usbip path of the WSL era is gone (C42).
#
# The device currently has to carry the stock vendor_boot while the reader
# runs: our payload vendor_boot holds a FAT payload that the stock kernel
# cannot use as initrd. Flash the stock image before the reader and restore the
# payload image afterwards (--stock-vb / --restore-vb).
#
# Usage: scripts/dev/read-log.sh [--no-build] [--keep-recovery] [--via-adb]
#          [--stock-vb PATH] [--restore-vb PATH] [reader args]
#   --via-adb        adb is up in Android: 'adb reboot recovery'; this only reaches
#                    a reader if build/recovery/recovery-boot.img is what the
#                    recovery partition holds (the default path boots it with
#                    fastboot and needs no flash)
#   --stock-vb PATH  flash this vendor_boot (the stock one) before booting the
#                    reader; the stock kernel cannot use our FAT payload as initrd
#   --restore-vb PATH flash this vendor_boot (the UniXNU payload one) after the
#                    read, so the next kernel run starts from the right state
#   ADB, FASTBOOT    command names/paths (default: adb, fastboot)
#   WAIT             seconds to wait for adb (default 180)
#   RETURN_WAIT      seconds to wait for fastboot (default 60)
#   FASTBOOT_TIMEOUT seconds before a fastboot command is killed (default 120)
#   FASTBOOT_RETRIES attempts for a timed-out fastboot command (default 3)
set -euo pipefail
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
IMAGE=$ROOT/build/recovery/recovery-boot.img
ADB=${ADB:-adb}
FASTBOOT=${FASTBOOT:-fastboot}
WAIT=${WAIT:-180}
RETURN_WAIT=${RETURN_WAIT:-60}
FASTBOOT_TIMEOUT=${FASTBOOT_TIMEOUT:-120}
FASTBOOT_RETRIES=${FASTBOOT_RETRIES:-3}

build=1
keep=0
via_adb=0
stock_vb=
restore_vb=
reader_args=()
while [ $# -gt 0 ]; do
	case "$1" in
		--no-build) build=0 ;;
		--keep-recovery) keep=1 ;;
		--via-adb) via_adb=1 ;;
		--stock-vb) stock_vb=$2; shift ;;
		--restore-vb) restore_vb=$2; shift ;;
		*) reader_args+=("$1") ;;
	esac
	shift
done

if [ "$build" = 1 ] || [ ! -f "$IMAGE" ]; then
	python3 "$ROOT/scripts/build-recovery.py"
fi

# A server started by another user cannot open /dev/bus/usb; restart it as us.
$ADB kill-server >/dev/null 2>&1 || true
$ADB start-server >/dev/null 2>&1 || true

adb_serial() {
	$ADB devices 2>/dev/null | awk 'NR > 1 && $2 ~ /^(device|recovery|sideload)$/ { print $1; exit }'
}

fastboot_serial() {
	$FASTBOOT devices 2>/dev/null | awk 'NF { print $1; exit }'
}

# The first fastboot command after the tablet (re)enumerates can sit on
# "< waiting for any device >" and never return, although `fastboot devices`
# lists it and a second process works. Kill it after FASTBOOT_TIMEOUT and
# retry; a command that fails before the timeout is reported as is.
fb() {
	local attempt rc
	for ((attempt = 1; attempt <= FASTBOOT_RETRIES; attempt++)); do
		timeout "$FASTBOOT_TIMEOUT" "$FASTBOOT" "$@" && return 0
		rc=$?
		if [ "$rc" -ne 124 ]; then
			echo "read-log: fastboot $1 failed (rc=$rc)" >&2
			return "$rc"
		fi
		echo "read-log: fastboot $1 timed out after ${FASTBOOT_TIMEOUT}s (attempt $attempt/$FASTBOOT_RETRIES)" >&2
		if [ -z "$(fastboot_serial)" ]; then
			echo "read-log: no fastboot device after the timeout" >&2
			return 124
		fi
		sleep 2
	done
	echo "read-log: fastboot $1 still timing out after ${FASTBOOT_RETRIES} attempts" >&2
	return 124
}

wait_for() {
	local deadline=$((SECONDS + $1))
	shift
	while [ -z "$("$@")" ]; do
		if [ "$SECONDS" -ge "$deadline" ]; then
			return 1
		fi
		sleep 2
	done
	"$@"
}

serial=$(adb_serial)
if [ -n "$serial" ] && [ "$via_adb" = 1 ]; then
	echo "read-log: adb $serial is not the reader; rebooting to recovery"
	$ADB -s "$serial" reboot recovery
	sleep 5
	serial=
fi

if [ -z "$serial" ] && [ "$via_adb" = 1 ]; then
	serial=$(wait_for "$WAIT" adb_serial) || {
		echo "read-log: adb did not come back within ${WAIT}s" >&2
		exit 1
	}
fi

if [ -z "$serial" ]; then
	if ! $FASTBOOT devices 2>/dev/null | grep -q .; then
		echo "read-log: no fastboot device; put the tablet in fastboot (power + volume down)" >&2
		exit 1
	fi
	if [ -n "$stock_vb" ]; then
		echo "read-log: flashing stock vendor_boot $stock_vb"
		fb flash vendor_boot "$stock_vb" || exit 1
		fb reboot-bootloader || exit 1
		sleep 10
		if ! wait_for "$RETURN_WAIT" fastboot_serial >/dev/null; then
			echo "read-log: fastboot did not return after the vendor_boot flash" >&2
			exit 1
		fi
	fi
	echo "read-log: booting $IMAGE"
	fb boot "$IMAGE"
	serial=$(wait_for "$WAIT" adb_serial) || {
		echo "read-log: adb did not appear within ${WAIT}s; check the recovery UI and USB" >&2
		exit 1
	}
fi

# The reader needs uid=0. A recovery image built before service.adb.root=1
# starts adbd as shell; restart it once and let the USB tree settle.
if ! $ADB -s "$serial" shell id 2>/dev/null | grep -q 'uid=0'; then
	echo "read-log: adbd is not root; restarting it as root"
	$ADB -s "$serial" root >/dev/null 2>&1 || true
	sleep 5
	$ADB kill-server >/dev/null 2>&1 || true
	$ADB start-server >/dev/null 2>&1 || true
	for _ in $(seq 1 30); do
		if $ADB -s "$serial" shell id 2>/dev/null | grep -q 'uid=0'; then
			break
		fi
		sleep 2
	done
fi

echo "read-log: adb $serial"
ADB="$ADB" python3 "$ROOT/scripts/read-yudi-log.py" --serial "$serial" \
	--output "$ROOT/logs" "${reader_args[@]}"

if [ "$keep" = 0 ]; then
	$ADB -s "$serial" reboot bootloader >/dev/null 2>&1 || true
	if returned=$(wait_for "$RETURN_WAIT" fastboot_serial); then
		echo "read-log: back in fastboot ($returned)"
		if [ -n "$restore_vb" ]; then
			echo "read-log: restoring payload vendor_boot $restore_vb"
			fb flash vendor_boot "$restore_vb" || true
		fi
	else
		echo "read-log: fastboot did not reappear within ${RETURN_WAIT}s; the device may need a manual fastboot entry" >&2
	fi
elif [ -n "$restore_vb" ]; then
	echo "read-log: --keep-recovery leaves the device in recovery; $restore_vb not restored" >&2
fi
