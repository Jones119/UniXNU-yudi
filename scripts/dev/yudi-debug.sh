#!/bin/bash
# Fixed interactive debug loop for the yudi bring-up (2026-12-04).
#
# Why this exists: scripts/dev/read-log.sh is written for unattended runs and
# retries a timed-out fastboot command three times with a 120 s timeout each, so
# one stuck step looks like a multi-minute hang. This script gives every step a
# short deadline and prints a timestamp, so a slow step is visibly "device is
# re-enumerating" instead of "command is stuck".
#
# Run it OUTSIDE the tool sandbox (device nodes are otherwise refused):
#   yudi-debug.sh check
#   yudi-debug.sh flash-vb [image]     # default: out/.../vendor_boot/vendor_boot.img
#   yudi-debug.sh boot [image]         # default: out/.../boot/boot.img
#   yudi-debug.sh read-log             # stock vb -> reader -> log -> restore our vb
#   yudi-debug.sh restore-vb
set -uo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
T=${YUDI_OUT:-/home/gaojie/work/out/yudi/ipados-17.7.11-21H461/yudi}
SERIAL=${SERIAL:-5329c7f4}
STOCK_VB=${STOCK_VB:-$ROOT/.cache/firmware/yudi-stock/images/vendor_boot.img}
OUR_VB=${OUR_VB:-$T/vendor_boot/vendor_boot.img}
BOOT_IMG=${BOOT_IMG:-$T/boot/boot.img}
READER=${READER:-$ROOT/build/recovery/recovery-boot.img}
FB_TIMEOUT=${FB_TIMEOUT:-20}
ADB_WAIT=${ADB_WAIT:-300}
# A/B experiment (C175): SLOT=a keeps Android's stock vendor_boot on a; SLOT=b
# carries our payload. The partition suffix is explicit so read-log can never
# overwrite the inactive slot by accident. Empty SLOT restores the old behavior.
SLOT=${SLOT:-a}
VB_PART=${VB_PART:-vendor_boot_$SLOT}

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
fb() { timeout "$FB_TIMEOUT" fastboot -s "$SERIAL" "$@"; }

have_fastboot() { fastboot devices 2>/dev/null | grep -q "$SERIAL"; }

wait_fastboot() {
	local _
	for _ in $(seq 1 10); do
		sleep 2
		if have_fastboot; then
			log "fastboot back"
			return 0
		fi
	done
	log "fastboot did not come back within 20 s"
	return 1
}

wait_adb() {
	# A server left behind by an interrupted command cannot open the device node
	# and reports "no permissions"; restarting it is the fix (2026-12-04).
	adb kill-server >/dev/null 2>&1 || true
	adb start-server >/dev/null 2>&1 || true
	local i
	for i in $(seq 1 $((ADB_WAIT / 10))); do
		if adb devices 2>/dev/null | awk 'NR > 1 && ($2 == "device" || $2 == "recovery") { found = 1 } END { exit !found }'; then
			log "adb up after $((i * 10)) s"
			return 0
		fi
		log "wait adb $((i * 10)) s"
		sleep 10
	done
	log "adb did not come up within ${ADB_WAIT} s"
	return 1
}

cmd_check() {
	log "fastboot: $(fastboot devices 2>/dev/null | tr '\n' ' ')"
	log "adb: $(adb devices 2>/dev/null | awk 'NR > 1' | tr '\n' ' ')"
	log "stale fastboot processes:"
	pgrep -a fastboot || echo "  none"
	log "images:"
	sha256sum "$OUR_VB" "$BOOT_IMG" 2>/dev/null
}

cmd_flash_vb() {
	local img=${1:-$OUR_VB}
	have_fastboot || { log "no fastboot device $SERIAL"; return 1; }
	log "flash $VB_PART $(basename "$img") $(sha256sum "$img" | cut -c1-12)"
	fb flash "$VB_PART" "$img" || return 1
	log "START $(date '+%Y-%m-%d %H:%M:%S')"
}

cmd_boot() {
	local img=${1:-$BOOT_IMG}
	log "boot $(basename "$img")"
	fb boot "$img" || return 1
	log "BOOT-ISSUED $(date '+%Y-%m-%d %H:%M:%S')"
}

cmd_read_log() {
	have_fastboot || { log "no fastboot device $SERIAL"; return 1; }
	log "1/6 flash stock $VB_PART"
	fb flash "$VB_PART" "$STOCK_VB" || return 1
	log "2/6 reboot-bootloader"
	fb reboot-bootloader || true
	wait_fastboot || return 1
	log "3/6 boot reader"
	fb boot "$READER" || return 1
	log "4/6 wait adb"
	wait_adb || return 1
	log "5/6 read log"
	(cd "$ROOT" && python3 scripts/read-yudi-log.py --serial "$SERIAL" --output logs) || return 1
	log "6/6 restore payload $VB_PART"
	adb -s "$SERIAL" reboot bootloader >/dev/null 2>&1 || true
	wait_fastboot || return 1
	fb flash "$VB_PART" "$OUR_VB" || return 1
	log "restored payload $VB_PART"
}

cmd_set_slot() {
	local slot=${1:-a}
	[ "$slot" = a ] || [ "$slot" = b ] || { log "slot must be a or b"; return 2; }
	have_fastboot || { log "no fastboot device $SERIAL"; return 1; }
	fb set_active "$slot" || return 1
	log "active slot -> $slot"
}

cmd_slot() {
	have_fastboot || { log "no fastboot device $SERIAL"; return 1; }
	fb getvar current-slot 2>&1 | grep -E "current-slot|Finished" || true
	fb getvar partition-size:vendor_boot_a 2>&1 | grep -E "partition-size|Finished" || true
	fb getvar partition-size:vendor_boot_b 2>&1 | grep -E "partition-size|Finished" || true
}

case "${1:-check}" in
	check) cmd_check ;;
	flash-vb) shift; cmd_flash_vb "$@" ;;
	boot) shift; cmd_boot "$@" ;;
	read-log) cmd_read_log ;;
	restore-vb) cmd_flash_vb "$OUR_VB" ;;
	set-slot) shift; cmd_set_slot "$@" ;;
	slot) cmd_slot ;;
	*)
		echo "usage: SLOT=a|b $0 check|flash-vb [img]|boot [img]|read-log|restore-vb|set-slot a|b|slot" >&2
		exit 2
		;;
esac
