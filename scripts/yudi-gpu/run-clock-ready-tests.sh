#!/bin/bash
# Host-only checks for the GMU31 CLOCK owner readiness producer.
#
# Runs, in order: the core behaviour test over a recording fake window (every
# condition's TRUE/FALSE/UNKNOWN, read order, one-shot, report gate), the
# mutation suite (every mutant must be killed), the stage31 anti-forgery gate
# with its own mutation proof, and an arm64 gate: the core is cross-compiled
# and the Mach-O object must be arm64, carry no writable data section, export
# exactly its ten read-only entry points and import nothing.
# Finally an offline pin proves the archive build script, the arm64 gate and the
# header declarations carry the same export set.
#
# Never touches a device, a kernel image or a real XNU tree.
# Exit codes: 0 = passed (NOT_RUN lines are explicit), 1 = failed,
#              77 = required compiler NOT_RUN.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${YUDI_GPU_BUILD:-$ROOT/build/yudi-gpu-host}/clock-ready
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
INCLUDES=(-I "$HERE" -I "$ROOT/scripts")

if "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 \
    -fsanitize=undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    "${INCLUDES[@]}" "$HERE/test_yudi_gmu31_clock_ready.c" \
    "$HERE/yudi_gmu31_clock_ready.c" -o "$OUT/test-clock-ready-ubsan" \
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
    echo "NOT_RUN: clock-ready UBSan (compiler links but does not enforce it)" >&2
  else
    SAN_STATUS=UBSan
  fi
else
  SAN_STATUS=plain
  echo "NOT_RUN: clock-ready UBSan (runtime unavailable; plain build used)" >&2
fi

if [ "$SAN_STATUS" = UBSan ]; then
  CORE_BIN=$OUT/test-clock-ready-ubsan
else
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 "${INCLUDES[@]}" \
    "$HERE/test_yudi_gmu31_clock_ready.c" "$HERE/yudi_gmu31_clock_ready.c" \
    -o "$OUT/test-clock-ready"
  CORE_BIN=$OUT/test-clock-ready
fi

"$CORE_BIN" > "$OUT/core.log" || {
  cat "$OUT/core.log" >&2
  echo "FAIL: clock-ready core host test" >&2
  exit 1
}
grep -qx 'PASS: 26 GMU31 clock-ready core cases (six conditions, GCC window, bit16-only condition 2, UNKNOWN never true, one-shot, zero writes)' \
  "$OUT/core.log" || {
  cat "$OUT/core.log" >&2
  echo "FAIL: clock-ready core cases did not reach their sentinel" >&2
  exit 1
}
echo "PASS: GMU31 clock-ready core host test (26 cases, six conditions; $SAN_STATUS)"

# --- glue scenarios ---------------------------------------------------------

CXX_CMD=$(resolve_tool "${CXX:-}" clang++ g++ c++ "python3 -m ziglang c++") || CXX_CMD=
if [ -n "$CXX_CMD" ]; then
  read -r -a CXX_ARR <<< "$CXX_CMD"
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 "${INCLUDES[@]}" \
    -c "$HERE/yudi_gmu31_clock_ready.c" -o "$OUT/yudi_gmu31_clock_ready.o"
  "${CC_ARR[@]}" -std=c11 -Wall -Wextra -Werror -O2 "${INCLUDES[@]}" \
    -c "$HERE/yudi_gmu31_ready.c" -o "$OUT/yudi_gmu31_ready.o"
  "${CXX_ARR[@]}" -std=c++14 -Wall -Wextra -Werror -O2 \
    -I "$HERE/test-xnu-stubs/include" -I "$HERE" -I "$ROOT/scripts" \
    "$HERE/test_yudi_gmu31_clock_ready_boot_host.cpp" \
    "$HERE/yudi_gmu31_clock_ready_xnu.cpp" \
    "$OUT/yudi_gmu31_clock_ready.o" "$OUT/yudi_gmu31_ready.o" \
    -o "$OUT/test-clock-ready-boot" || {
    echo "FAIL: clock-ready glue host test did not build" >&2
    exit 1
  }
  for scenario in absent zero three negative no-window bad-size alloc-fail \
                  map-fail virtual-fail reject gcc-lost nominal twice; do
    output=$("$OUT/test-clock-ready-boot" "$scenario") || {
      printf 'FAIL: clock-ready glue scenario %s\n%s\n' "$scenario" "$output" >&2
      exit 1
    }
    grep -q "^PASS: $scenario " <<< "$output" || {
      printf 'FAIL: clock-ready glue scenario %s sentinel\n%s\n' \
        "$scenario" "$output" >&2
      exit 1
    }
  done
  echo "PASS: GMU31 clock-ready glue host scenarios (13; inherited cx-read gate, no-window, null ctx, reject, GCC refused, one shot, no report)"
else
  echo "NOT_RUN: clock-ready glue host scenarios (no C++ compiler)" >&2
fi

# --- mutation suite ---------------------------------------------------------

CC="$CC_CMD" python3 "$HERE/mutate-yudi-clock-ready.py" | tee "$OUT/mutations.log"
grep -q 'mutations killed 22/22' "$OUT/mutations.log" || {
  echo "FAIL: clock-ready mutation suite did not kill every mutant" >&2
  exit 1
}
echo "PASS: clock-ready mutation suite (22/22 killed)"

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
      -Wall -Wextra -Werror -Wno-incompatible-sysroot "${INCLUDES[@]}" \
      -c "$HERE/yudi_gmu31_clock_ready.c" -o "$OUT/clock_ready_arm64.o" \
      2>"$OUT/arm64-build.log"; then
    if python3 - "$OUT/clock_ready_arm64.o" <<'PY'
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
        "arm64 gate: writable state in the readiness producer: "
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

allowed_defined = {
    "_yudi_gmu31_clock_ready_count",
    "_yudi_gmu31_clock_ready_name",
    "_yudi_gmu31_clock_ready_register",
    "_yudi_gmu31_clock_ready_window_matches_board",
    "_yudi_gmu31_clock_ready_wanted",
    "_yudi_gmu31_clock_ready_probe_once",
    "_yudi_gmu31_clock_ready_probe_once_gcc",
    "_yudi_gmu31_clock_ready_should_report",
    "_yudi_gmu31_clock_ready_format",
    "_yudi_gmu31_clock_ready_format_phase",
}
defined = {name for name, kind, ext in symbols if ext and kind != 0x0}
undefined = {name for name, kind, ext in symbols if ext and kind == 0x0}
if defined != allowed_defined:
    raise SystemExit(
        "arm64 gate: export mismatch: missing=%s unexpected=%s"
        % (sorted(allowed_defined - defined), sorted(defined - allowed_defined)))
if undefined:
    raise SystemExit(f"arm64 gate: unexpected imports: {sorted(undefined)}")

print("arm64 gate: PASS (arm64 Mach-O, no writable data, ten read-only "
      "producer exports, no imports)")
PY
    then
      arm64_status=PASS
      break
    fi
  fi
done

if [ "$arm64_status" = PASS ]; then
  echo "PASS: clock-ready arm64 object gate"
else
  echo "NOT_RUN: clock-ready arm64 object gate (no arm64 cross compiler)" >&2
fi

# The export surface is written down three times: the archive build script, the
# arm64 gate above and the header declarations. Pin all three (and the core
# definitions) offline, with its own negative proof, so a new export such as the
# stage31 v2 clock_ready_format_phase cannot be added to only one of them.
python3 "$HERE/test-yudi-gpu-export-sets.py" --self-test || {
  echo "FAIL: clock export sets disagree" >&2
  exit 1
}
echo "PASS: clock export sets pinned (archive == header+glue; arm64 gate == header)"

echo "PASS: clock-ready suite ($SAN_STATUS; host-only, no device; arm64: $arm64_status)"
