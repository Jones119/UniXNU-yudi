#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 CX diting-style enable core.

Each mutation is a single textual edit to yudi_gmu31_cx_enable.c. The host test
must fail for every mutant; a surviving mutant means the busy/already-on/
already-out zero-write gates, the read-modify-write mask, the timeout and delay
caps, the poison rule, the UNREAD status form, the boot-arg selector or the
formatter consistency checks are untested. No device access and no kernel build.

Equivalent mutants are excluded on purpose: the per-offset bound checks and the
32-bit wrap check are all subsumed by the largest offset (0x3153c) and by the
board-window equality check, so removing any of them cannot change behaviour.
They stay in the source as defense in depth; the alignment check and the
hw-ctrl bound check, which do change behaviour, are mutated.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-cx-enable.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_cx_enable.c"

SOURCES = [
    "test_yudi_gmu31_cx_enable.c",
    "yudi_gmu31_cx_enable.c",
    "yudi_gmu31_cx_read.c",
]

MUTATIONS = [
    (
        "N01",
        "write GDSCR even when HW_CONTROL owns the domain",
        "    if ((gdscr_before & YUDI_GMU31_CX_EN_HW_CONTROL) != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "N02",
        "accept an unaligned window base",
        "    if (window_size == 0u || (window_base & 3u) != 0u ||\n",
        "    if (window_size == 0u || 0 != 0u ||\n",
    ),
    (
        "N03",
        "skip the post-ack GDSCR readback",
        "    rc = ops->read32(ops->ctx, YUDI_GMU31_CX_EN_GDSCR_OFFSET, &out->gdscr_after);\n",
        "    rc = 0;\n",
    ),
    (
        "N04",
        "allow a second attempt in the same boot",
        "    if (state->attempts != 0u) return YUDI_GMU31_CX_EN_ERR_REPEAT;\n",
        "    if (0) return YUDI_GMU31_CX_EN_ERR_REPEAT;\n",
    ),
    (
        "N05",
        "leave CLK_DIS_WAIT at the read value instead of 8",
        "           (YUDI_GMU31_CX_EN_CLK_DIS_WAIT_VALUE\n"
        "            << YUDI_GMU31_CX_EN_CLK_DIS_WAIT_SHIFT);\n",
        "           (0u << YUDI_GMU31_CX_EN_CLK_DIS_WAIT_SHIFT);\n",
    ),
    (
        "N06",
        "never clear SW_COLLAPSE (only touch the wait field)",
        "    return (before & ~(uint32_t)YUDI_GMU31_CX_EN_WRITE_MASK) |\n",
        "    return (before & ~(uint32_t)YUDI_GMU31_CX_EN_CLK_DIS_WAIT_MASK) |\n",
    ),
    (
        "N07",
        "strip every bit outside the mask instead of preserving it",
        "    return (before & ~(uint32_t)YUDI_GMU31_CX_EN_WRITE_MASK) |\n",
        "    return ((before & (uint32_t)YUDI_GMU31_CX_EN_WRITE_MASK) & 0u) |\n",
    ),
    (
        "N08",
        "accept the first poll result as the ack",
        "        if ((hw_ctrl & YUDI_GMU31_CX_EN_PWR_ON) != 0u) break;\n",
        "        if (1) break;\n",
    ),
    (
        "N09",
        "poll one extra time past the cap",
        "    for (uint32_t poll = 0; poll < YUDI_GMU31_CX_EN_POLL_LIMIT; ++poll) {\n",
        "    for (uint32_t poll = 0; poll <= YUDI_GMU31_CX_EN_POLL_LIMIT; ++poll) {\n",
    ),
    (
        "N10",
        "drop the 1 us settle between write and poll",
        "    ops->delay_us(ops->ctx, YUDI_GMU31_CX_EN_ENABLE_DELAY_US);\n",
        "    (void)0;\n",
    ),
    (
        "N11",
        "continue into readback and entries after a timeout",
        "    if (rc || (hw_ctrl & YUDI_GMU31_CX_EN_PWR_ON) == 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "N12",
        "enable the path for any value of two or more",
        "    if (value == 2) return YUDI_GMU31_CX_EN_MODE_ENABLE;\n",
        "    if (value >= 2) return YUDI_GMU31_CX_EN_MODE_ENABLE;\n",
    ),
    (
        "N13",
        "format a busy record that still claims a delay",
        "            result->read_mask != 0u || result->delays_us != 0u ||\n"
        "            (result->gdscr_before & YUDI_GMU31_CX_EN_HW_CONTROL) == 0u)\n",
        "            result->read_mask != 0u || 0u != 0u ||\n"
        "            (result->gdscr_before & YUDI_GMU31_CX_EN_HW_CONTROL) == 0u)\n",
    ),
    (
        "N14",
        "delay once more after the final failed poll",
        "        if (poll + 1u < YUDI_GMU31_CX_EN_POLL_LIMIT) {\n",
        "        if (poll + 1u <= YUDI_GMU31_CX_EN_POLL_LIMIT) {\n",
    ),
    (
        "N15",
        "write even though PWR_ON already reads powered",
        "    if ((gdscr_before & YUDI_GMU31_CX_EN_PWR_ON) != 0u) {\n",
        "    if ((gdscr_before & 0u) != 0u) {\n",
    ),
    (
        "N16",
        "write even though SW_COLLAPSE is already clear",
        "    if ((gdscr_before & YUDI_GMU31_CX_EN_SW_COLLAPSE) == 0u) {\n",
        "    if ((gdscr_before & YUDI_GMU31_CX_EN_SW_COLLAPSE) != 0u) {\n",
    ),
    (
        "N17",
        "read the powered gate from the collapse bit",
        "    if ((gdscr_before & YUDI_GMU31_CX_EN_PWR_ON) != 0u) {\n",
        "    if ((gdscr_before & YUDI_GMU31_CX_EN_SW_COLLAPSE) != 0u) {\n",
    ),
    (
        "N18",
        "print a fabricated zero instead of UNREAD when no status read landed",
        "        if (result->polls == 0u)\n            put_text(&w, \"UNREAD\");\n"
        "        else\n            put_hex32(&w, result->hw_ctrl_final);\n",
        "        put_hex32(&w, result->hw_ctrl_final);\n",
    ),
    (
        "N19",
        "format an already-on record whose GDSCR does not read powered",
        "            (result->gdscr_before & YUDI_GMU31_CX_EN_PWR_ON) == 0u)\n",
        "            0u != 0u)\n",
    ),
    (
        "N20",
        "format an already-out record whose GDSCR is still collapsed",
        "            (result->gdscr_before & YUDI_GMU31_CX_EN_SW_COLLAPSE) != 0u ||\n",
        "            0u != 0u ||\n",
    ),
]


def main() -> int:
    cc = os.environ.get("CC", "clang")
    if not cc.strip():
        print("NOT_RUN: no C compiler (CC is empty)", file=sys.stderr)
        return 77
    compiler = shlex.split(cc)
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-cx-enable-mut-") as tmp:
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
            compile_cmd = compiler + [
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
