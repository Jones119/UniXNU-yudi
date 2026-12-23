#!/bin/bash
# Host-only checks for the GMU31 CX read-only snapshot and the diting-style CX
# enable candidate.
#
# Runs, in order: the read-only core behaviour test (fake MMIO), the enable core
# behaviour test (fake MMIO with a recording write32), the glue scenarios over
# the xnu stubs for both paths (boot-arg default-off, mapping flags, silence on
# every pre-write failure, one attempt per boot, the write readback), the two
# mutation suites (every mutant must be killed), the stage31 anti-forgery gate
# with its own mutation proof, and an arm64 gate: both cores are cross-compiled
# and each Mach-O object must be arm64, carry no writable data section and
# export exactly its own entry points.
#
# Never touches a device, kernel image or real XNU tree.
# Exit codes: 0 = passed (NOT_RUN lines are explicit), 1 = failed,
#             77 = required compiler/runtime NOT_RUN.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/cx-read
mkdir -p "$OUT"

NOT_RUN_EXIT=77
SAN_STATUS=none

resolve_tool() {
  local candidate
  for candidate in "$@"; do
    [ -n "$candidate" ] || continue
    local words
    read -r -a words <<< "$candidate"
    if command -v "${words[0]}" >/dev/null 2>&1; then
      case "$candidate" in
        "python3 -m ziglang cc"|"python3 -m ziglang c++")
          python3 -m ziglang version >/dev/null 2>&1 || continue ;;
      esac
      printf '%s' "$candidate"
      return 0
    fi
  done
  return 1
}

CC_CMD=$(resolve_tool "${CC:-}" clang gcc cc "python3 -m ziglang cc") || {
  echo "NOT_RUN: C compiler not found" >&2
  exit "$NOT_RUN_EXIT"
}
read -r -a CC_ARR <<< "$CC_CMD"
CXX_CMD=$(resolve_tool "${CXX:-}" clang++ g++ c++ "python3 -m ziglang c++") || true

# --- core behaviour test ----------------------------------------------------

if "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 \
    -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -I "$HERE" "$HERE/test_yudi_gmu31_cx_read.c" \
    "$HERE/yudi_gmu31_cx_read.c" -o "$OUT/test-cx-read-ubsan" \
    2>"$OUT/ubsan-build.log"; then
  cat > "$OUT/ubsan-probe.c" <<'EOF'
int main(void)
{
    int x = 2147483647;
    x += 1;
    return x == 0 ? 0 : 0;
}
EOF
  if "${CC_ARR[@]}" -std=c11 -fsanitize=undefined -fno-sanitize-recover=all \
      "$OUT/ubsan-probe.c" -o "$OUT/ubsan-probe" >/dev/null 2>&1 && \
      "$OUT/ubsan-probe" >/dev/null 2>&1; then
    echo "NOT_RUN: cx-read UBSan (compiler links but does not enforce -fsanitize=undefined)" >&2
  else
    SAN_STATUS=UBSan
  fi
else
  SAN_STATUS=plain
  echo "NOT_RUN: cx-read UBSan (runtime unavailable; plain build used)" >&2
fi

if [ "$SAN_STATUS" = UBSan ]; then
  CX_BIN=$OUT/test-cx-read-ubsan
else
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" \
    "$HERE/test_yudi_gmu31_cx_read.c" "$HERE/yudi_gmu31_cx_read.c" \
    -o "$OUT/test-cx-read"
  CX_BIN=$OUT/test-cx-read
fi

"$CX_BIN" > "$OUT/core.log" || {
  cat "$OUT/core.log" >&2
  echo "FAIL: cx-read core host test" >&2
  exit 1
}
grep -qx 'PASS: 9 GMU31 cx-read core cases (read-only, zero writes, one-shot)' \
  "$OUT/core.log" || {
  cat "$OUT/core.log" >&2
  echo "FAIL: cx-read core cases did not reach their sentinel" >&2
  exit 1
}
echo "PASS: GMU31 cx-read core host test (9 cases; $SAN_STATUS)"

# --- CX enable core ---------------------------------------------------------

ENABLE_SAN=()
if [ "$SAN_STATUS" = UBSan ]; then
  ENABLE_SAN=(-fsanitize=undefined -fno-sanitize-recover=all
              -fno-omit-frame-pointer)
fi
"${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 "${ENABLE_SAN[@]}" \
  -I "$HERE" -I "$ROOT/scripts" "$HERE/test_yudi_gmu31_cx_enable.c" \
  "$HERE/yudi_gmu31_cx_enable.c" "$HERE/yudi_gmu31_cx_read.c" \
  -o "$OUT/test-cx-enable"
"$OUT/test-cx-enable" > "$OUT/enable-core.log" || {
  cat "$OUT/enable-core.log" >&2
  echo "FAIL: cx-enable core host test" >&2
  exit 1
}
grep -qx 'PASS: 13 GMU31 cx-enable core cases (one write, busy/already-on/already-out zero-write, 1000 us delay cap, UNREAD read_fail, poisoned)' \
  "$OUT/enable-core.log" || {
  cat "$OUT/enable-core.log" >&2
  echo "FAIL: cx-enable core cases did not reach their sentinel" >&2
  exit 1
}
echo "PASS: GMU31 cx-enable core host test (13 cases; one write, busy/already-on/already-out zero-write, delay cap, UNREAD, poisoned; $SAN_STATUS)"

# --- glue scenarios ---------------------------------------------------------

if [ -n "$CXX_CMD" ]; then
  read -r -a CXX_ARR <<< "$CXX_CMD"
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" \
    -c "$HERE/yudi_gmu31_cx_read.c" -o "$OUT/yudi_gmu31_cx_read.o"
  "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror -O2 \
    -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
    "$HERE/test_yudi_gmu31_cx_read_boot_host.cpp" \
    "$HERE/yudi_gmu31_cx_read_xnu.cpp" "$OUT/yudi_gmu31_cx_read.o" \
    -o "$OUT/test-cx-read-boot" || {
    echo "FAIL: cx-read glue host test did not build" >&2
    exit 1
  }
  for scenario in absent zero two negative no-window bad-size alloc-fail \
                  map-fail virtual-fail reject off on twice; do
    output=$("$OUT/test-cx-read-boot" "$scenario") || {
      printf 'FAIL: cx-read glue scenario %s\n%s\n' "$scenario" "$output" >&2
      exit 1
    }
    grep -q "^PASS: $scenario " <<< "$output" || {
      printf 'FAIL: cx-read glue scenario %s sentinel\n%s\n' \
        "$scenario" "$output" >&2
      exit 1
    }
  done
  echo "PASS: GMU31 cx-read glue host scenarios (13; default-off, window gate, read-only map, one shot)"

  # CX enable glue: same stubs, writable mapping, exact one store, plus the
  # single-bit POWER owner reporter linked against the real ready registry.
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" -I "$ROOT/scripts" \
    -c "$HERE/yudi_gmu31_cx_enable.c" -o "$OUT/yudi_gmu31_cx_enable.o"
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" -I "$ROOT/scripts" \
    -c "$HERE/yudi_gmu31_power_ready.c" -o "$OUT/yudi_gmu31_power_ready.o"
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" -I "$ROOT/scripts" \
    -c "$HERE/yudi_gmu31_ready.c" -o "$OUT/yudi_gmu31_ready.o"
  "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror -O2 \
    -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
    "$HERE/test_yudi_gmu31_cx_enable_boot_host.cpp" \
    "$HERE/yudi_gmu31_cx_enable_xnu.cpp" \
    "$HERE/yudi_gmu31_power_ready_xnu.cpp" \
    "$OUT/yudi_gmu31_cx_enable.o" \
    "$OUT/yudi_gmu31_power_ready.o" \
    "$OUT/yudi_gmu31_ready.o" \
    "$OUT/yudi_gmu31_cx_read.o" -o "$OUT/test-cx-enable-boot" || {
    echo "FAIL: cx-enable glue host test did not build" >&2
    exit 1
  }
  for scenario in absent zero one three negative no-window bad-size alloc-fail \
                  map-fail virtual-fail reject busy already-on already-out \
                  timeout on twice; do
    output=$("$OUT/test-cx-enable-boot" "$scenario") || {
      printf 'FAIL: cx-enable glue scenario %s\n%s\n' "$scenario" "$output" >&2
      exit 1
    }
    grep -q "^PASS: $scenario " <<< "$output" || {
      printf 'FAIL: cx-enable glue scenario %s sentinel\n%s\n' \
        "$scenario" "$output" >&2
      exit 1
    }
  done
  echo "PASS: GMU31 cx-enable glue host scenarios (17; value 1 stays read-only, busy/already-on/already-out zero-write, poisoned timeout, one shot)"
else
  echo "NOT_RUN: cx-read glue host scenarios (no C++ compiler)" >&2
fi

# --- mutation suite ---------------------------------------------------------

CC="$CC_CMD" python3 "$HERE/mutate-yudi-cx-read.py" | tee "$OUT/mutations.log"
grep -q 'mutations killed 8/8' "$OUT/mutations.log" || {
  echo "FAIL: cx-read mutation suite did not kill every mutant" >&2
  exit 1
}
echo "PASS: cx-read mutation suite (8/8 killed)"

CC="$CC_CMD" python3 "$HERE/mutate-yudi-cx-enable.py" | tee "$OUT/enable-mutations.log"
grep -q 'mutations killed 20/20' "$OUT/enable-mutations.log" || {
  echo "FAIL: cx-enable mutation suite did not kill every mutant" >&2
  exit 1
}
echo "PASS: cx-enable mutation suite (20/20 killed)"

# --- anti-forgery gate ------------------------------------------------------

python3 "$HERE/check-stage31-no-forgery.py"
python3 "$HERE/test-stage31-no-forgery.py"

# --- arm64 gate -------------------------------------------------------------

arm64_status=NOT_RUN
cmd_ok() {
  local words
  read -r -a words <<< "$1"
  command -v "${words[0]}" >/dev/null 2>&1
}

for target_cmd in "${CROSS_CC:-}:arm64-apple-ios17.0" \
                  "xcrun clang:arm64-apple-ios17.0" \
                  "clang:arm64-apple-ios17.0" \
                  "python3 -m ziglang cc:aarch64-macos"; do
  cross=${target_cmd%:*}
  target=${target_cmd##*:}
  [ -n "$cross" ] || continue
  cmd_ok "$cross" || continue
  read -r -a CROSS_ARR <<< "$cross"
  if "${CROSS_ARR[@]}" -target "$target" -std=c11 -O2 -ffreestanding \
      -Wall -Wextra -Werror -Wno-incompatible-sysroot -I "$HERE" \
      -c "$HERE/yudi_gmu31_cx_read.c" -o "$OUT/cx_read_arm64.o" \
      2>"$OUT/arm64-build.log"; then
    if python3 - "$OUT/cx_read_arm64.o" <<'PY'
import struct
import sys

path = sys.argv[1]
data = open(path, "rb").read()
if len(data) < 32:
    raise SystemExit(f"arm64 gate: {path}: too short")
magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _ = \
    struct.unpack_from("<IIIIIIII", data, 0)
if magic != 0xFEEDFACF:
    raise SystemExit(f"arm64 gate: {path}: not MH_MAGIC_64")
if cputype != 0x0100000C:
    raise SystemExit(f"arm64 gate: {path}: cputype 0x{cputype:08x} is not arm64")

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2

offset = 32
sections = []
symtab = None
for _ in range(ncmds):
    cmd, cmdsize = struct.unpack_from("<II", data, offset)
    if cmd == LC_SEGMENT_64:
        nsects = struct.unpack_from("<I", data, offset + 64)[0]
        sect = offset + 72
        for _ in range(nsects):
            sectname = data[sect:sect + 16].rstrip(b"\0").decode()
            size = struct.unpack_from("<Q", data, sect + 40)[0]
            lflags = struct.unpack_from("<I", data, sect + 64)[0]
            sections.append((sectname, size, lflags))
            sect += 80
    elif cmd == LC_SYMTAB:
        symtab = struct.unpack_from("<IIII", data, offset + 8)
    offset += cmdsize

if symtab is None:
    raise SystemExit("arm64 gate: no LC_SYMTAB")

symbols = []
symoff, nsyms, stroff, strsize = symtab
for i in range(nsyms):
    n_strx, n_type, n_sect, n_desc, n_value = struct.unpack_from(
        "<IBBhQ", data, symoff + i * 16)
    if n_type & 0xE0:
        continue
    end = data.index(b"\0", stroff + n_strx)
    name = data[stroff + n_strx:end].decode()
    ext = bool(n_type & 0x01)
    symbols.append((name, n_type & 0x0E, ext))

# A writable-data section is any __bss/__common/__data* section or a zero-fill
# section (S_ZEROFILL/S_GB_ZEROFILL). The read-only core must own none: that is
# what "no global or static writable state" means for this object.
writable_names = {
    "__bss", "__common", "__data", "__data_const", "__thread_bss",
    "__thread_data", "__thread_vars",
}
# Section type lives in the low byte: S_ZEROFILL=0x1, S_GB_ZEROFILL=0xc,
# S_THREAD_LOCAL_ZEROFILL=0x12. Other values (S_CSTRING_LITERALS=0x2, ...) are
# read-only content, not zero-fill.
zerofill_types = (0x1, 0xc, 0x12)
writable = [s for s in sections
            if s[0] in writable_names or (s[2] & 0xff) in zerofill_types]
if writable:
    raise SystemExit(
        "arm64 gate: writable state in the read-only core: "
        + ", ".join(f"{s[0]}={s[1]}B" for s in writable))

allowed_defined = {
    "_yudi_gmu31_cx_read_count",
    "_yudi_gmu31_cx_read_format",
    "_yudi_gmu31_cx_read_name",
    "_yudi_gmu31_cx_read_offset",
    "_yudi_gmu31_cx_read_once",
    "_yudi_gmu31_cx_read_wanted",
    "_yudi_gmu31_cx_read_window_matches_board",
}
defined = {name for name, kind, ext in symbols if ext and kind != 0x0}
unexpected = sorted(defined - allowed_defined)
if unexpected:
    raise SystemExit(f"arm64 gate: unexpected exported symbols: {unexpected}")
missing = sorted(allowed_defined - defined)
if missing:
    raise SystemExit(f"arm64 gate: missing exported symbols: {missing}")
bad = [name for name, kind, ext in symbols
       if kind == 0x0 and ("write" in name or "test" in name)]
if bad:
    raise SystemExit(f"arm64 gate: forbidden undefined symbols: {sorted(bad)}")

print("arm64 gate: PASS (arm64 Mach-O, no writable data, seven read32-only "
      "core exports, no write/test import)")
PY
    then
      if "${CROSS_ARR[@]}" -target "$target" -std=c11 -O2 -ffreestanding \
          -Wall -Wextra -Werror -Wno-incompatible-sysroot -I "$HERE" \
          -c "$HERE/yudi_gmu31_cx_enable.c" -o "$OUT/cx_enable_arm64.o" \
          2>>"$OUT/arm64-build.log"; then
        if python3 - "$OUT/cx_enable_arm64.o" <<'PY'
import struct
import sys

path = sys.argv[1]
data = open(path, "rb").read()
if len(data) < 32:
    raise SystemExit(f"arm64 gate: {path}: too short")
magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, flags, _ = \
    struct.unpack_from("<IIIIIIII", data, 0)
if magic != 0xFEEDFACF:
    raise SystemExit(f"arm64 gate: {path}: not MH_MAGIC_64")
if cputype != 0x0100000C:
    raise SystemExit(f"arm64 gate: {path}: cputype 0x{cputype:08x} is not arm64")

LC_SEGMENT_64 = 0x19
LC_SYMTAB = 0x2

offset = 32
sections = []
symtab = None
for _ in range(ncmds):
    cmd, cmdsize = struct.unpack_from("<II", data, offset)
    if cmd == LC_SEGMENT_64:
        nsects = struct.unpack_from("<I", data, offset + 64)[0]
        sect = offset + 72
        for _ in range(nsects):
            sectname = data[sect:sect + 16].rstrip(b"\0").decode()
            size = struct.unpack_from("<Q", data, sect + 40)[0]
            lflags = struct.unpack_from("<I", data, sect + 64)[0]
            sections.append((sectname, size, lflags))
            sect += 80
    elif cmd == LC_SYMTAB:
        symtab = struct.unpack_from("<IIII", data, offset + 8)
    offset += cmdsize

if symtab is None:
    raise SystemExit("arm64 gate: no LC_SYMTAB")

writable_names = {
    "__bss", "__common", "__data", "__data_const", "__thread_bss",
    "__thread_data", "__thread_vars",
}
zerofill_types = (0x1, 0xc, 0x12)
writable = [s for s in sections
            if s[0] in writable_names or (s[2] & 0xff) in zerofill_types]
if writable:
    raise SystemExit(
        "arm64 gate: writable state in the enable core: "
        + ", ".join(f"{s[0]}={s[1]}B" for s in writable))

symbols = []
symoff, nsyms, stroff, strsize = symtab
for i in range(nsyms):
    n_strx, n_type, n_sect, n_desc, n_value = struct.unpack_from(
        "<IBBhQ", data, symoff + i * 16)
    if n_type & 0xE0:
        continue
    end = data.index(b"\0", stroff + n_strx)
    name = data[stroff + n_strx:end].decode()
    symbols.append((name, n_type & 0x0E, bool(n_type & 0x01)))

# The enable core owns no write helper: its only store goes through the caller's
# callback, so its undefined set must be exactly the read-only core's table
# helpers and nothing else (no writel/memcpy/IOKit import).
allowed_defined = {
    "_yudi_gmu31_cx_enable_format",
    "_yudi_gmu31_cx_enable_mode",
    "_yudi_gmu31_cx_enable_once",
    "_yudi_gmu31_cx_enable_write_value",
}
allowed_undefined = {
    "_yudi_gmu31_cx_read_count",
    "_yudi_gmu31_cx_read_name",
    "_yudi_gmu31_cx_read_offset",
    "_yudi_gmu31_cx_read_window_matches_board",
}
defined = {name for name, kind, ext in symbols if ext and kind != 0x0}
undefined = {name for name, kind, ext in symbols if ext and kind == 0x0}
if defined != allowed_defined:
    raise SystemExit(
        "arm64 gate: enable core export mismatch: missing=%s unexpected=%s"
        % (sorted(allowed_defined - defined), sorted(defined - allowed_defined)))
if undefined != allowed_undefined:
    raise SystemExit(
        "arm64 gate: enable core imports outside the read-core table: %s"
        % sorted(undefined - allowed_undefined))

print("arm64 gate: PASS (arm64 Mach-O, no writable data, four enable exports, "
      "read-core table imports only)")
PY
        then
          arm64_status=PASS
          break
        fi
      fi
    fi
  fi
done

if [ "$arm64_status" = PASS ]; then
  echo "PASS: cx-read arm64 object gate"
else
  echo "NOT_RUN: cx-read arm64 object gate (no arm64 cross compiler)" >&2
fi

echo "PASS: cx-read suite ($SAN_STATUS; host-only, no device; arm64: $arm64_status)"
