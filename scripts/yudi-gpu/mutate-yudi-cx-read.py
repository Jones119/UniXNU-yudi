#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 CX read-only snapshot core.

Each mutation is a single textual edit to yudi_gmu31_cx_read.c. The host test
must fail for every mutant; a surviving mutant means a read-only guard, the
one-shot rule or the boot-arg predicate is untested. No device access and no
kernel build.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-cx-read.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_cx_read.c"

SOURCES = [
    "test_yudi_gmu31_cx_read.c",
    "yudi_gmu31_cx_read.c",
]

MUTATIONS = [
    (
        "M01",
        "ignore GDSCR bit31 and read GPUCC even when the gate is off",
        "    if ((gdscr & YUDI_GMU31_CX_READ_GDSCR_POWER_ON) == 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M02",
        "drop the per-offset window bound check",
        "        if ((uint64_t)kEntries[i].offset + 4u > (uint64_t)window_size)\n"
        "            return 0;\n",
        "        if (0)\n"
        "            return 0;\n",
    ),
    (
        "M03",
        "allow a second snapshot in the same boot",
        "    if (state->attempts != 0u) return YUDI_GMU31_CX_READ_ERR_REPEAT;\n",
        "    if (0) return YUDI_GMU31_CX_READ_ERR_REPEAT;\n",
    ),
    (
        "M04",
        "swap the first two RCG offsets",
        '    { 0x31318u, "gmu_rcg_cmd" },\n',
        '    { 0x3131cu, "gmu_rcg_cmd" },\n',
    ),
    (
        "M05",
        "report a failed read as success",
        "    return YUDI_GMU31_CX_READ_ERR_READ;\n",
        "    return YUDI_GMU31_CX_READ_OK;\n",
    ),
    (
        "M06",
        "enable the snapshot for any nonzero boot argument",
        "    return present != 0 && value == 1 ? 1 : 0;\n",
        "    return present != 0 && value >= 1 ? 1 : 0;\n",
    ),
    (
        "M07",
        "format a record that is missing entries",
        "            result->read_mask != (1u << YUDI_GMU31_CX_READ_COUNT) - 1u ||\n",
        "            0u != 0u ||\n",
    ),
    (
        "M08",
        "read a resolved window that is not the board window",
        "    if (!yudi_gmu31_cx_read_window_matches_board(window_base, window_size)) {\n",
        "    if (0) {\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-cx-read-mut-") as tmp:
        for ident, description, old, new in MUTATIONS:
            count = original.count(old)
            if count != 1:
                print(f"{ident}: BAD MUTATION anchor count={count}",
                      file=sys.stderr)
                return 2
            mutated_path = os.path.join(tmp, TARGET)
            with open(mutated_path, "w", encoding="utf-8") as handle:
                handle.write(original.replace(old, new, 1))
            sources = [
                os.path.join(tmp, TARGET) if name == TARGET
                else os.path.join(HERE, name)
                for name in SOURCES
            ]
            binary = os.path.join(tmp, f"mutant-{ident}")
            compile_cmd = cc + [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=undefined",
                "-fno-sanitize-recover=all",
                "-fno-omit-frame-pointer",
                "-I", HERE,
                "-I", os.path.join(ROOT, "scripts"),
            ] + sources + ["-o", binary]
            compiled = subprocess.run(compile_cmd, capture_output=True,
                                      text=True)
            if compiled.returncode != 0:
                print(f"{ident} ({description}): COMPILE_FAIL "
                      f"rc={compiled.returncode}")
                print(compiled.stderr[-800:], file=sys.stderr)
                return 3
            run = subprocess.run([binary], capture_output=True, text=True)
            if run.returncode != 0:
                print(f"{ident} ({description}): KILLED")
                killed += 1
            else:
                print(f"{ident} ({description}): SURVIVED")
                survived.append(ident)
    print(f"mutations killed {killed}/{len(MUTATIONS)}")
    if survived:
        print("SURVIVED: " + ", ".join(survived), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
