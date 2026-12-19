#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 stage5 platform-preparation validator.

Each mutation is a single textual edit to yudi_gmu31_stage5.c. The host unit
test must fail for every mutant; a surviving mutant means a stage5 guard is
untested. No device access and no kernel build.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-gmu31-stage5.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_stage5.c"

SOURCES = [
    "test_yudi_gmu31_stage5.c",
    "yudi_gmu31_stage5.c",
    "yudi_gmu31_ready.c",
    "yudi_gmu31_platform.c",
    "yudi_gmu_platform.c",
]

MUTATIONS = [
    (
        "M01",
        "ignore a duplicated ADT node",
        "    if (record->ambiguous != 0u || record->core.ambiguous != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M02",
        "ignore an embedded v1 validation failure",
        "    if (core_evaluate(record, &core) != YUDI_GMU31_PLATFORM_OK) {\n",
        "    if (core_evaluate(record, &core) != YUDI_GMU31_PLATFORM_OK && 0) {\n",
    ),
    (
        "M03",
        "accept a GMU interrupt other than the recorded SPI",
        "    if (core.irq != YUDI_GMU31_STAGE5_GMU_IRQ) {\n",
        "    if (0) {\n",
    ),
    (
        "M04",
        "accept a record without an RSCC window",
        "    if ((record->observed_mask & YUDI_GMU31_STAGE5_OBS_RSCC) == 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M05",
        "ignore a window that differs from the recorded window",
        "    if (base != want_base || size != want_size) return -2;\n",
        "    if (0 && (base != want_base || size != want_size)) return -2;\n",
    ),
    (
        "M06",
        "accept a wrong HFI interrupt",
        "    } else if (record->hfi_irq != YUDI_GMU31_STAGE5_HFI_IRQ &&\n",
        "    } else if (0 &&\n",
    ),
    (
        "M07",
        "accept a wrong GPU interrupt",
        "    } else if (record->gpu_irq != YUDI_GMU31_STAGE5_GPU_IRQ &&\n",
        "    } else if (0 &&\n",
    ),
    (
        "M08",
        "accept a clock list missing a required name",
        "    } else if ((record->clock_name_mask != YUDI_GMU31_STAGE5_CLOCK_NAMES ||\n",
        "    } else if ((0 ||\n",
    ),
    (
        "M09",
        "accept an unrecognised clock name",
        "                record->clock_unknown != 0u) &&\n",
        "                0u) &&\n",
    ),
    (
        "M10",
        "treat unready owners as ready",
        "        uint32_t absent = yudi_gmu31_ready_required() & ~ready;\n",
        "        uint32_t absent = 0u;\n",
    ),
    (
        "M11",
        "report prepared even when a check failed",
        "    if (status.error == YUDI_GMU31_STAGE5_OK) {\n        status.gmu_base",
        "    if (1) {\n        status.gmu_base",
    ),
    (
        "M12",
        "skip the record version guard",
        "    if (record->struct_version != YUDI_GMU31_STAGE5_VERSION ||\n",
        "    if (0 ||\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-gmu31-stage5-mut-") as tmp:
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
                "-DYUDI_GMU31_READY_HOST_TEST",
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
