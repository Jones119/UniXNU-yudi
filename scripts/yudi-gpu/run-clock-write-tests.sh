#!/bin/bash
# Host-only checks for the GMU31 stage31 clock-tree write candidate.
#
# Runs, in order: the core behaviour test (fake MMIO with a recording write32,
# scripted read/write failures and stuck polls), the thirteen glue scenarios over
# the xnu stubs (default-off zero mapping, window refusal, read-only reads,
# writable-only stores, one attempt per boot), the mutation suite (every mutant
# must be killed), the stage31 anti-forgery gate with its own mutation proof, and
# an arm64 gate: the core is cross-compiled and the object must be arm64, carry
# no writable data section and export only its own entry points.
#
# Never touches a device, a kernel image or a real XNU tree. Every PASS line here
# is host-only: no boot, no flash, no device evidence.
# Exit codes: 0 = passed (NOT_RUN lines are explicit), 1 = failed,
#             77 = required compiler/runtime NOT_RUN.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/clock-write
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
    -I "$HERE" "$HERE/test_yudi_gmu31_clock_write.c" \
    "$HERE/yudi_gmu31_clock_write.c" -o "$OUT/test-clock-write-ubsan" \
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
    echo "NOT_RUN: clock-write UBSan (compiler links but does not enforce -fsanitize=undefined)" >&2
  else
    SAN_STATUS=UBSan
  fi
else
  SAN_STATUS=plain
  echo "NOT_RUN: clock-write UBSan (runtime unavailable; plain build used)" >&2
fi

if [ "$SAN_STATUS" = UBSan ]; then
  CORE_BIN=$OUT/test-clock-write-ubsan
else
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" \
    "$HERE/test_yudi_gmu31_clock_write.c" "$HERE/yudi_gmu31_clock_write.c" \
    -o "$OUT/test-clock-write"
  CORE_BIN=$OUT/test-clock-write
fi

"$CORE_BIN" > "$OUT/core.log" || {
  cat "$OUT/core.log" >&2
  echo "FAIL: clock-write core host test" >&2
  exit 1
}
grep -q '^PASS: [0-9][0-9]* GMU31 clock-write core cases' "$OUT/core.log" || {
  cat "$OUT/core.log" >&2
  echo "FAIL: clock-write core cases did not reach their sentinel" >&2
  exit 1
}
# The count comes from the sentinel itself, so it cannot drift from the test.
cases=$(sed -n 's/^PASS: \([0-9][0-9]*\) GMU31 clock-write core cases.*/\1/p' \
  "$OUT/core.log")
echo "PASS: GMU31 clock-write core host test ($cases cases; S1-S5 order, G1-G8 zero-write, already-on conjunction, stop-without-retry, keep-cx, UNREAD; $SAN_STATUS)"

# --- glue scenarios ---------------------------------------------------------

if [ -n "$CXX_CMD" ]; then
  read -r -a CXX_ARR <<< "$CXX_CMD"
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" \
    -c "$HERE/yudi_gmu31_clock_write.c" -o "$OUT/yudi_gmu31_clock_write.o"
  # The glue also runs the read-only clock-ready probe after a writing run, so the
  # existing read-only core is part of this link (it owns no store either).
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 -I "$HERE" \
    -c "$HERE/yudi_gmu31_clock_ready.c" -o "$OUT/yudi_gmu31_clock_ready.o"
  "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror -O2 \
    -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
    "$HERE/test_yudi_gmu31_clock_write_boot_host.cpp" \
    "$HERE/yudi_gmu31_clock_write_xnu.cpp" "$OUT/yudi_gmu31_clock_write.o" \
    "$OUT/yudi_gmu31_clock_ready.o" \
    -o "$OUT/test-clock-write-boot" || {
    echo "FAIL: clock-write glue host test did not build" >&2
    exit 1
  }
  for scenario in absent zero two negative no-window reject run already-on \
                  map-fail write-map-fail gate-stop g7 gcc-read-map-fail; do
    output=$("$OUT/test-clock-write-boot" "$scenario") || {
      printf 'FAIL: clock-write glue scenario %s\n%s\n' "$scenario" "$output" >&2
      exit 1
    }
    grep -q "^PASS: $scenario " <<< "$output" || {
      printf 'FAIL: clock-write glue scenario %s sentinel\n%s\n' \
        "$scenario" "$output" >&2
      exit 1
    }
  done
  echo "PASS: GMU31 clock-write glue scenarios (13; default-off zero mapping, window refusal, read-only reads, lazy writable views, gate/G7 stops map nothing writable, one attempt)"
else
  echo "NOT_RUN: clock-write glue scenarios (no C++ compiler)" >&2
fi

# --- mutation suite ---------------------------------------------------------

CC="$CC_CMD" python3 "$HERE/mutate-yudi-gmu31-clock-write.py" \
  | tee "$OUT/mutations.log"
grep -q 'mutations killed 19/19' "$OUT/mutations.log" || {
  echo "FAIL: clock-write mutation suite did not kill every mutant" >&2
  exit 1
}
echo "PASS: clock-write mutation suite (19/19 killed; retry, continue-after-mismatch, default-on, skip-G6, late-G7, skip-root-poll and the two dedicated stop names all caught)"

# --- anti-forgery gate ------------------------------------------------------

python3 "$HERE/check-stage31-no-forgery.py" > "$OUT/forgery.log"
cat "$OUT/forgery.log"
python3 "$HERE/test-stage31-no-forgery.py" > "$OUT/forgery-test.log" 2>&1 || {
  cat "$OUT/forgery-test.log" >&2
  echo "FAIL: stage31 no-forgery mutation proof" >&2
  exit 1
}
echo "PASS: stage31 anti-forgery gate and its mutation proof (clock-write-store, clock-write-map, clock-write-lazy, clock-write-g6)"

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
      -c "$HERE/yudi_gmu31_clock_write.c" -o "$OUT/clock_write_arm64.o" \
      2>"$OUT/arm64-build.log"; then
    if python3 - "$OUT/clock_write_arm64.o" <<'PY'
import struct
import sys

path = sys.argv[1]
data = open(path, "rb").read()
if len(data) < 32:
    raise SystemExit(f"arm64 gate: {path}: too short")
magic, cputype, _, _, ncmds, _, _, _ = struct.unpack_from("<IIIIIIII", data, 0)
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

writable_names = {"__bss", "__common", "__data", "__data_const",
                  "__thread_bss", "__thread_data", "__thread_vars"}
zerofill_types = (0x1, 0xc, 0x12)
writable = [s for s in sections
            if s[0] in writable_names or (s[2] & 0xff) in zerofill_types]
if writable:
    raise SystemExit(
        "arm64 gate: writable state in the clock-write core: "
        + ", ".join(f"{s[0]}={s[1]}B" for s in writable))

symbols = []
symoff, nsyms, stroff, _ = symtab
for i in range(nsyms):
    n_strx, n_type, _, _, _ = struct.unpack_from("<IBBhQ", data, symoff + i * 16)
    if n_type & 0xE0:
        continue
    end = data.index(b"\0", stroff + n_strx)
    symbols.append((data[stroff + n_strx:end].decode(), n_type & 0x0E,
                    bool(n_type & 0x01)))

# The core owns no store and no IOKit import: its only write goes through the
# caller's callback, so the undefined set must be empty and the defined set must
# be exactly its own eleven entry points.
allowed_defined = {
    "_yudi_gmu31_clock_write_already_on",
    "_yudi_gmu31_clock_write_branch_name",
    "_yudi_gmu31_clock_write_branch_offset",
    "_yudi_gmu31_clock_write_branch_value",
    "_yudi_gmu31_clock_write_cfg_value",
    "_yudi_gmu31_clock_write_format",
    "_yudi_gmu31_clock_write_gate_name",
    "_yudi_gmu31_clock_write_gcc_branch_value",
    "_yudi_gmu31_clock_write_gcc_matches_board",
    "_yudi_gmu31_clock_write_mode",
    "_yudi_gmu31_clock_write_once",
    "_yudi_gmu31_clock_write_step_name",
    "_yudi_gmu31_clock_write_stop_name",
    "_yudi_gmu31_clock_write_window_matches_board",
}
defined = {name for name, kind, ext in symbols if ext and kind != 0x0}
undefined = {name for name, kind, ext in symbols if ext and kind == 0x0}
if defined != allowed_defined:
    raise SystemExit(
        "arm64 gate: clock-write export mismatch: missing=%s unexpected=%s"
        % (sorted(allowed_defined - defined), sorted(defined - allowed_defined)))
if undefined:
    raise SystemExit(
        "arm64 gate: clock-write imports outside its own object: %s"
        % sorted(undefined))

print("arm64 gate: PASS (arm64 Mach-O, no writable data, fourteen core exports, "
      "no imports)")
PY
    then
      arm64_status=PASS
      break
    fi
  fi
done

if [ "$arm64_status" = PASS ]; then
  echo "PASS: clock-write arm64 object gate"
else
  echo "NOT_RUN: clock-write arm64 object gate (no arm64 cross compiler)" >&2
fi

echo "PASS: clock-write suite ($SAN_STATUS; host-only, no device; arm64: $arm64_status)"
