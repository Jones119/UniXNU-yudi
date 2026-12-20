#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 CLOCK read-only observation extension.

Each mutation is a single textual edit to yudi_gmu31_clk_read_ext.c. The host
test must fail for every mutant; a survivor means one of the shapes this task
calls out is untested:

  * a changing word printed as stable;
  * a failed read printed as 0x00000000 (or as a stable zero);
  * a read outside the declared window still issued.

No device access, no kernel build and no XNU tree.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-clk-read-ext.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_clk_read_ext.c"

SOURCES = [
    "test_yudi_gmu31_clk_read_ext.c",
    "yudi_gmu31_clk_read_ext.c",
]

MUTATIONS = [
    (
        "M01",
        "ignore the last sample so a changing word prints as stable",
        "    for (unsigned i = 1; i < YUDI_GMU31_CLK_READ_EXT_SAMPLES; ++i) {\n"
        "        if (out->sample[item][i] != first) equal = 0;\n"
        "    }\n",
        "    if (out->sample[item][1] != first) equal = 0;\n",
    ),
    (
        "M02",
        "treat a failed read as a zero sample",
        "        if (read(ctx, offset, &word) != 0) {\n"
        "            mark(out, item, YUDI_GMU31_CLK_READ_EXT_READ_FAILED,\n"
        "                 YUDI_GMU31_CLK_READ_EXT_REASON_READ_FAILED);\n"
        "            return 1;\n"
        "        }\n",
        "        if (read(ctx, offset, &word) != 0) word = 0;\n",
    ),
    (
        "M03",
        "read past the declared window bound",
        "        if ((uint64_t)kGpuOffsets[i] + 4u > (uint64_t)window_size) "
        "return 0;\n",
        "        if (0) return 0;\n",
    ),
    (
        "M04",
        "read a window that is not the board window",
        "    if (!yudi_gmu31_clk_read_ext_window_matches_board(window_base,\n"
        "                                                      window_size)) {\n",
        "    if (0) {\n",
    ),
    (
        "M05",
        "allow a second attempt in the same boot",
        "    if (state->attempts != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M06",
        "run the extension for any cx-read value",
        "    return present == 1 && value >= YUDI_GMU31_CLK_READ_EXT_MIN_MODE "
        "&&\n"
        "                   value <= YUDI_GMU31_CLK_READ_EXT_MAX_MODE\n"
        "               ? 1\n"
        "               : 0;\n",
        "    return present == 1 && value != 0 ? 1 : 0;\n",
    ),
    (
        "M07",
        "count a missing GCC window as a stable sample",
        "        mark(out, 2u, YUDI_GMU31_CLK_READ_EXT_UNREAD,\n"
        "             YUDI_GMU31_CLK_READ_EXT_REASON_NO_GCC_WINDOW);\n",
        "        mark(out, 2u, YUDI_GMU31_CLK_READ_EXT_STABLE,\n"
        "             YUDI_GMU31_CLK_READ_EXT_REASON_NONE);\n",
    ),
    (
        "M08",
        "accept a GCC window that is not the board tuple",
        "    if (gcc_base != YUDI_GMU31_CLK_READ_EXT_GCC_BASE ||\n"
        "        gcc_size != YUDI_GMU31_CLK_READ_EXT_GCC_SIZE)\n"
        "        return 0;\n",
        "    if (0 && (gcc_base | gcc_size) != 0u)\n"
        "        return 0;\n",
    ),
    (
        "M09",
        "sample only one word and call it stable",
        "    for (unsigned i = 0; i < YUDI_GMU31_CLK_READ_EXT_SAMPLES; ++i) {\n",
        "    for (unsigned i = 0; i < 1u; ++i) {\n",
    ),
    (
        "M10",
        "count two reads per successful sample",
        "        ++out->reads;\n",
        "        out->reads += 2u;\n",
    ),
    (
        "M11",
        "print an unread item that claims samples",
        "        case YUDI_GMU31_CLK_READ_EXT_UNREAD:\n"
        "            if (len != 0u) return 0;\n",
        "        case YUDI_GMU31_CLK_READ_EXT_UNREAD:\n",
    ),
    (
        "M12",
        "trust a STABLE label whose samples differ",
        "            if (len != YUDI_GMU31_CLK_READ_EXT_SAMPLES || !equal) "
        "return 0;\n",
        "            if (len != YUDI_GMU31_CLK_READ_EXT_SAMPLES) return 0;\n",
    ),
    (
        "M13",
        "print an unread sample as 0x00000000",
        "                if (k < result->read_len[i])\n"
        "                    put_hex(&w, result->sample[i][k], 8u);\n"
        "                else\n"
        "                    put_text(&w, \"UNREAD\");\n",
        "                put_hex(&w, result->sample[i][k], 8u);\n",
    ),
    (
        "M14",
        "a rejected window does not consume the attempt",
        "    state->attempts = 1u;\n",
        "    state->attempts = 0u;\n",
    ),
    (
        "M15",
        "sample the GX offset twice instead of GX then CX",
        "    YUDI_GMU31_CLK_READ_EXT_CX_HW_CTRL,\n",
        "    YUDI_GMU31_CLK_READ_EXT_GX_GDSCR,\n",
    ),
    (
        "M16",
        "print item lines for a rejected window",
        "    if (result->outcome != "
        "YUDI_GMU31_CLK_READ_EXT_OUTCOME_WINDOW_REJECTED) {\n",
        "    if (1) {\n",
    ),
    (
        "M17",
        "trust a CHANGING label whose samples are equal",
        "            if (len != YUDI_GMU31_CLK_READ_EXT_SAMPLES || equal) "
        "return 0;\n",
        "            if (len != YUDI_GMU31_CLK_READ_EXT_SAMPLES) return 0;\n",
    ),
    (
        "M18",
        "mark a failed walk as a clean sampled record",
        "    out->outcome = failed ? YUDI_GMU31_CLK_READ_EXT_OUTCOME_READ_FAIL\n"
        "                          : YUDI_GMU31_CLK_READ_EXT_OUTCOME_SAMPLED;\n",
        "    out->outcome = YUDI_GMU31_CLK_READ_EXT_OUTCOME_SAMPLED;\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-clk-read-ext-mut-") as tmp:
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
