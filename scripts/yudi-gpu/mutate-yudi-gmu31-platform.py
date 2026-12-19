#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 platform record validation core.

Each mutation is a single textual edit to yudi_gmu31_platform.c. The host unit
test must fail for every mutant; a surviving mutant means a resolution guard is
untested. No device access and no kernel build.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-gmu31-platform.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_platform.c"

SOURCES = [
    "test_yudi_gmu31_platform_resolve.c",
    "yudi_gmu31_platform.c",
    "yudi_gmu_platform.c",
]

MUTATIONS = [
    (
        "M01",
        "accept a record without a GMU node",
        "    if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_GMU_NODE) == 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M02",
        "skip the window alignment/shape check",
        "    if ((base & 0xfffu) != 0u || (size & 0xfffu) != 0u) return 0;\n",
        "",
    ),
    (
        "M03",
        "ignore a GMU window that differs from the board evidence",
        "    } else if (!window_matches_board(record->gmu_base, record->gmu_size,\n"
        "                                     YUDI_GMU_PLATFORM_GMU_BASE,\n"
        "                                     YUDI_GMU_PLATFORM_GMU_SIZE)) {\n",
        "    } else if (0) {\n",
    ),
    (
        "M04",
        "skip the interrupt range check",
        "        } else if (record->irq == 0u ||\n"
        "                   record->irq > YUDI_GMU31_PLATFORM_IRQ_MAX) {\n",
        "        } else if (0) {\n",
    ),
    (
        "M05",
        "accept an empty firmware name",
        "    if (length == 0u || length >= YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME)\n",
        "    if (length >= YUDI_GMU31_PLATFORM_MAX_FIRMWARE_NAME)\n",
    ),
    (
        "M06",
        "accept a firmware name with a path separator",
        "        if (c == '/' || c == '\\\\' || c == ':') return 0;\n",
        "",
    ),
    (
        "M07",
        "treat unready prerequisites as ready",
        "        if (absent != 0u) {\n",
        "        if (0) {\n",
    ),
    (
        "M08",
        "report prepared even when a check failed",
        "    if (status.error == YUDI_GMU31_PLATFORM_OK) {\n"
        "        status.gmu_base = record->gmu_base;\n",
        "    if (1) {\n"
        "        status.gmu_base = record->gmu_base;\n",
    ),
    (
        "M09",
        "skip the record version/size guard",
        "    if (record->struct_version != YUDI_GMU31_PLATFORM_VERSION ||\n"
        "        record->struct_size != (uint32_t)sizeof(*record)) {\n",
        "    if (0) {\n",
    ),
    (
        "M10",
        "ignore an ambiguous platform tree",
        "    if (record->ambiguous != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M11",
        "accept a record without a GPU window",
        "        if ((record->observed_mask & YUDI_GMU31_PLATFORM_OBS_GPU_WINDOW) ==\n"
        "            0u) {\n",
        "        if (0) {\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-gmu31-platform-mut-") as tmp:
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
