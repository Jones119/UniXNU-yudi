#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 CLOCK owner readiness producer.

Each mutation is a single textual edit to yudi_gmu31_clock_ready.c. The host
test must fail for every mutant; a survivor means one of the four shapes the
task calls out is untested:

  * reporting while one condition is still unknown or false;
  * folding UNKNOWN into TRUE;
  * decoding the wrong bit or dropping a bit from the row mask;
  * judging the wrong GPU GPLL0 branch, or reverting condition 2 to the
    retired bit15-and-bit16 predicate (decision §4.1).

No device access, no kernel build and no XNU tree.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-clock-ready.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_clock_ready.c"

SOURCES = [
    "test_yudi_gmu31_clock_ready.c",
    "yudi_gmu31_clock_ready.c",
]

MUTATIONS = [
    (
        "M01",
        "report whenever any condition is TRUE",
        "    out->report = ((t & YUDI_GMU31_CLK_READY_REQUIRED_MASK) ==\n"
        "                       YUDI_GMU31_CLK_READY_REQUIRED_MASK &&\n"
        "                   f == 0u &&\n"
        "                   (u & YUDI_GMU31_CLK_READY_REQUIRED_MASK) == 0u)\n"
        "                      ? 1u\n"
        "                      : 0u;\n",
        "    out->report = t != 0u ? 1u : 0u;\n",
    ),
    (
        "M02",
        "count an UNKNOWN verdict as TRUE",
        "        else if (out->state[i] == YUDI_GMU31_CLK_READY_FALSE)\n"
        "            f |= 1u << i;\n"
        "        else\n"
        "            u |= 1u << i;\n",
        "        else if (out->state[i] == YUDI_GMU31_CLK_READY_FALSE)\n"
        "            f |= 1u << i;\n"
        "        else\n"
        "            t |= 1u << i;\n",
    ),
    (
        "M03",
        "drop HW_CLK_CTRL (bit20) from the row mask",
        "    if ((cfg & YUDI_GMU31_CLK_READY_CFG_FIELD_MASK) !=\n"
        "        (row & YUDI_GMU31_CLK_READY_CFG_FIELD_MASK))\n",
        "    if ((cfg & 0x00371fu) !=\n"
        "        (row & 0x00371fu))\n",
    ),
    (
        "M04",
        "re-introduce the retired 0x9430 != 0 gate into cond4",
        "    ok = rcg_verdict(hub_cmd, hub_cfg, YUDI_GMU31_CLK_READY_HUB_ROW);\n",
        "    ok = rcg_verdict(hub_cmd, hub_cfg, YUDI_GMU31_CLK_READY_HUB_ROW) &&\n"
        "         div != 0u;\n",
    ),
    (
        "M05",
        "read the branch software EN bit instead of CLK_OFF",
        "        if ((cbc[i] & YUDI_GMU31_CLK_READY_CBCR_CLK_OFF) != 0u) ok = 0;\n",
        "        if ((cbc[i] & 1u) != 0u) ok = 0;\n",
    ),
    (
        "M21",
        "re-introduce 0x911c (delay-only) into cond5 CLK_OFF check",
        "    for (unsigned i = 0; i < 3u; ++i) {\n"
        "        if ((cbc[i] & YUDI_GMU31_CLK_READY_CBCR_CLK_OFF) != 0u) ok = 0;\n",
        "    for (unsigned i = 0; i < 4u; ++i) {\n"
        "        if ((cbc[i] & YUDI_GMU31_CLK_READY_CBCR_CLK_OFF) != 0u) ok = 0;\n",
    ),
    (
        "M22",
        "re-couple cond6 (measured-tap) into should_report()",
        "    if ((result->true_mask & req) != req ||\n"
        "        (result->unknown_mask & req) != 0u ||\n"
        "        result->false_mask != 0u)\n",
        "    (void)req;\n"
        "    if (result->true_mask != 0x3fu ||\n"
        "        result->unknown_mask != 0u ||\n"
        "        result->false_mask != 0u)\n",
    ),
    (
        "M06",
        "ignore ROOT_OFF when decoding an RCG",
        "    if ((cmd & YUDI_GMU31_CLK_READY_CMD_ROOT_OFF) != 0u) return 0;\n",
        "    if (0) return 0;\n",
    ),
    (
        "M07",
        "treat a failed read as a zero value",
        "    if (read32(ctx, offset, &word) != 0) return -1;\n",
        "    if (read32(ctx, offset, &word) != 0) word = 0;\n",
    ),
    (
        "M08",
        "allow a second attempt in the same boot",
        "    if (state->attempts != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M09",
        "read a window that is not the board window",
        "    if (!yudi_gmu31_clock_ready_window_matches_board(window_base,\n"
        "                                                     window_size)) {\n",
        "    if (0) {\n",
    ),
    (
        "M10",
        "drop the per-offset window bound check",
        "        if ((uint64_t)kReadOffsets[i] + 4u > (uint64_t)window_size) "
        "return 0;\n",
        "        if (0) return 0;\n",
    ),
    (
        "M11",
        "report gate ignores the probe's own report bit",
        "    if (result->report != 1u) return 0;\n",
        "    if (0) return 0;\n",
    ),
    (
        "M12",
        "report gate ignores a read-failure outcome",
        "    if (result->outcome != YUDI_GMU31_CLK_READY_OUTCOME_PROBED) "
        "return 0;\n",
        "    if (0) return 0;\n",
    ),
    (
        "M13",
        "a rejected window does not consume the attempt",
        "    state->attempts = 1u;\n",
        "    state->attempts = 0u;\n",
    ),
    (
        "M14",
        "run the producer for any cx-read value",
        "    return present == 1 && value >= YUDI_GMU31_CLK_READY_MIN_MODE &&\n"
        "                   value <= YUDI_GMU31_CLK_READY_MAX_MODE\n"
        "               ? 1\n"
        "               : 0;\n",
        "    return present == 1 && value != 0 ? 1 : 0;\n",
    ),
    (
        "M15",
        "trust a sliced read range without bounds checks",
        "        if (result->first_read[i] > result->read_count ||\n"
        "            result->read_len[i] > result->read_count)\n"
        "            return 0;\n",
        "        if (0)\n"
        "            return 0;\n",
    ),
    (
        "M16",
        "count a missing GCC window as proven",
        "        mark(out, 0u, YUDI_GMU31_CLK_READY_UNKNOWN,\n"
        "             YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);\n"
        "        mark(out, 1u, YUDI_GMU31_CLK_READY_UNKNOWN,\n"
        "             YUDI_GMU31_CLK_READY_REASON_NO_GCC_WINDOW);\n",
        "        mark(out, 0u, YUDI_GMU31_CLK_READY_TRUE,\n"
        "             YUDI_GMU31_CLK_READY_REASON_NONE);\n"
        "        mark(out, 1u, YUDI_GMU31_CLK_READY_TRUE,\n"
        "             YUDI_GMU31_CLK_READY_REASON_NONE);\n",
    ),
    (
        "M17",
        "accept a GCC window that is not the board tuple",
        "    if (gcc_base != YUDI_GMU31_CLK_READY_GCC_BASE ||\n"
        "        gcc_size != YUDI_GMU31_CLK_READY_GCC_SIZE)\n"
        "        return 0;\n",
        "    if (0 && (gcc_base | gcc_size) != 0u)\n"
        "        return 0;\n",
    ),
    (
        "M18",
        "judge the main branch (bit15) instead of the div branch (bit16)",
        "    ok = (branches & YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH) != 0u;\n",
        "    ok = (branches & YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH) != 0u;\n",
    ),
    (
        "M19",
        "revert condition 2 to bit15 and bit16 both set",
        "    ok = (branches & YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH) != 0u;\n",
        "    ok = (branches & (YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH |\n"
        "                      YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH)) ==\n"
        "         (YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH |\n"
        "          YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH);\n",
    ),
    (
        "M20",
        "accept either GPU GPLL0 branch request",
        "    ok = (branches & YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH) != 0u;\n",
        "    ok = (branches & (YUDI_GMU31_CLK_READY_GCC_MAIN_BRANCH |\n"
        "                      YUDI_GMU31_CLK_READY_GCC_DIV_BRANCH)) != 0u;\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-clock-ready-mut-") as tmp:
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
