#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the GMU31 stage31 clock-tree write candidate core.

Each mutation is a single textual edit to yudi_gmu31_clock_write.c. The host test
must fail for every mutant. A surviving mutant means one of these untested:

  * the stop-and-never-retry rule (a failed S1 readback, a stuck UPDATE poll),
  * the "a readback mismatch ends the sequence" rule for S1 and for the RCG CFG,
  * the default-off switch (only the exact value 1 may arm the write path),
  * the G6 permission gate (0x953c bit31) that allows the first write at all,
  * the already-on conjunction (GX GDSCR bit31 AND CX HW_CTRL bit31),
  * the CLK_DIS prohibition in the branch value,
  * the ROOT_EN clear protocol (clear-force tail, S5 clear),
  * the board window equality check,
  * the branch order contract,
  * the two dedicated stop names: S5's failed readback (not a refused write)
    and a judged channel that read CLK_DIS back after its request (not a poll
    timeout).

No device access, no kernel build, host compiler only.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-gmu31-clock-write.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_clock_write.c"

SOURCES = [
    "test_yudi_gmu31_clock_write.c",
    "yudi_gmu31_clock_write.c",
]

MUTATIONS = [
    (
        "W01",
        "retry the S1 request after the readback did not hold it",
        "    if (after != value) {\n"
        "        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;\n"
        "        return stop_at(r, 1u, YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK);\n"
        "    }\n",
        "    if (after != value) {\n"
        "        (void)wr(r, YUDI_GMU31_CLK_WRITE_WINDOW_GCC,\n"
        "                 YUDI_GMU31_CLK_WRITE_GCC_GPLL0_BRANCH, value);\n"
        "        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;\n"
        "        return stop_at(r, 1u, YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK);\n"
        "    }\n",
    ),
    (
        "W02",
        "continue after the S1 readback did not hold the request",
        "    if (after != value) {\n"
        "        r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;\n"
        "        return stop_at(r, 1u, YUDI_GMU31_CLK_WRITE_STOP_S1_READBACK);\n"
        "    }\n"
        "    r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_DONE;\n",
        "    r->out->s1_state = YUDI_GMU31_CLK_WRITE_STEP_DONE;\n",
    ),
    (
        "W03",
        "continue into UPDATE after the CFG readback mismatch",
        "    if ((value & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK) !=\n"
        "        (plan->row & YUDI_GMU31_CLK_WRITE_CFG_FIELD_MASK)) {\n"
        "        /* Never rewritten: a second write of the same CFG would be an\n"
        "         * unverified write. ROOT_EN stays set and the domain is kept. */\n"
        "        r->out->keep_cx = 1u;\n"
        "        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;\n"
        "        return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_CFG_MISMATCH);\n"
        "    }\n",
        "    if (0) {\n"
        "        r->out->keep_cx = 1u;\n"
        "        *plan->state = YUDI_GMU31_CLK_WRITE_STEP_STOPPED;\n"
        "        return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_CFG_MISMATCH);\n"
        "    }\n",
    ),
    (
        "W04",
        "arm the write path for any present boot argument value",
        "    return value == 1 ? YUDI_GMU31_CLK_WRITE_MODE_WRITE\n"
        "                      : YUDI_GMU31_CLK_WRITE_MODE_OFF;\n",
        "    (void)value;\n"
        "    return YUDI_GMU31_CLK_WRITE_MODE_WRITE;\n",
    ),
    (
        "W05",
        "skip the G6 CX HW_CTRL permission gate",
        "    if (!cx_read || (cx_hw_ctrl & YUDI_GMU31_CLK_WRITE_PWR_ON) == 0u)\n"
        "        return (int)YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON;\n",
        "    (void)cx_hw_ctrl;\n"
        "    (void)cx_read;\n"
        "    if (0)\n"
        "        return (int)YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON;\n",
    ),
    (
        "W06",
        "skip when either PWR_ON bit reads on instead of both",
        "    if (defined == 0u) return 0;\n"
        "    return on == defined ? 1 : 0;\n",
        "    if (defined == 0u) return 0;\n"
        "    return on != 0u ? 1 : 0;\n",
    ),
    (
        "W07",
        "treat an unreadable PWR_ON bit as on",
        "    if (gx_gdscr_read && (gx_gdscr & YUDI_GMU31_CLK_WRITE_PWR_ON) != 0u) ++on;\n",
        "    if (gx_gdscr_read || (gx_gdscr & YUDI_GMU31_CLK_WRITE_PWR_ON) != 0u) ++on;\n",
    ),
    (
        "W08",
        "let the branch value force CLK_DIS on",
        "    return (before & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) |\n"
        "           YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN;\n",
        "    return before | YUDI_GMU31_CLK_WRITE_CBCR_CLK_EN |\n"
        "           YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS;\n",
    ),
    (
        "W09",
        "leave ROOT_EN set at S5 for the GMU RCG",
        "    if ((gmu_cmd & YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN) != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "W10",
        "accept any window as the board window",
        "    return window_base == YUDI_GMU31_CLK_WRITE_WINDOW_BASE &&\n"
        "                   window_size == YUDI_GMU31_CLK_WRITE_WINDOW_SIZE\n"
        "               ? 1\n"
        "               : 0;\n",
        "    (void)window_base;\n"
        "    (void)window_size;\n"
        "    return 1;\n",
    ),
    (
        "W11",
        "drop the RCG clear-force tail after a ROOT_OFF timeout",
        "        if (wr(r, plan->window, plan->cmd_offset,\n"
        "               value & ~(uint32_t)YUDI_GMU31_CLK_WRITE_CMD_ROOT_EN)) {\n"
        "            r->out->keep_cx = 1u;\n"
        "            return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_WRITE);\n"
        "        }\n",
        "        if (0) {\n"
        "            r->out->keep_cx = 1u;\n"
        "            return stop_at(r, plan->step, YUDI_GMU31_CLK_WRITE_STOP_WRITE);\n"
        "        }\n",
    ),
    (
        "W12",
        "swap the second and third branch channels",
        "    case 1u: return YUDI_GMU31_CLK_WRITE_BRANCH_CXO;\n"
        "    case 2u: return YUDI_GMU31_CLK_WRITE_BRANCH_HUB;\n",
        "    case 1u: return YUDI_GMU31_CLK_WRITE_BRANCH_HUB;\n"
        "    case 2u: return YUDI_GMU31_CLK_WRITE_BRANCH_CXO;\n",
    ),
    (
        "W13",
        "poll one extra time past the clk_rcg2 budget",
        "static int poll_clear(Run *r, unsigned window, uint32_t offset, uint32_t mask,\n"
        "                      uint32_t *out_value, uint32_t *out_polls)\n"
        "{\n"
        "    for (uint32_t poll = 0; poll < YUDI_GMU31_CLK_WRITE_POLL_LIMIT; ++poll) {\n",
        "static int poll_clear(Run *r, unsigned window, uint32_t offset, uint32_t mask,\n"
        "                      uint32_t *out_value, uint32_t *out_polls)\n"
        "{\n"
        "    for (uint32_t poll = 0; poll <= YUDI_GMU31_CLK_WRITE_POLL_LIMIT; ++poll) {\n",
    ),
    (
        "W14",
        "retry the UPDATE request after the poll timed out",
        "    if (settled == 0) {\n"
        "        /* ROOT_EN is deliberately kept: clearing it after a stuck UPDATE is a\n"
        "         * second unverified write. */\n"
        "        r->out->keep_cx = 1u;\n",
        "    if (settled == 0) {\n"
        "        (void)wr(r, plan->window, plan->cmd_offset,\n"
        "                 cmd | YUDI_GMU31_CLK_WRITE_CMD_UPDATE);\n"
        "        r->out->keep_cx = 1u;\n",
    ),
    (
        "W15",
        "write ROOT_EN again even though it already reads set",
        "    if (root_owner) {\n",
        "    if (1) {\n",
    ),
    (
        "W16",
        "move the G7 CLK_DIS refusal out of the read-only gate phase",
        "        if ((value & YUDI_GMU31_CLK_WRITE_CBCR_CLK_DIS) != 0u) {\n"
        "            r->out->gate = YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;\n"
        "            return (int)YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;\n"
        "        }\n",
        "        if (0) {\n"
        "            r->out->gate = YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;\n"
        "            return (int)YUDI_GMU31_CLK_WRITE_GATE_G7_BRANCH_CLK_DIS;\n"
        "        }\n",
    ),
    (
        "W17",
        "poll ROOT_OFF only when this run set ROOT_EN",
        "    settled = poll_clear(r, plan->window, plan->cmd_offset,\n"
        "                         YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF, &value, &polls);\n",
        "    settled = root_owner\n"
        "                  ? poll_clear(r, plan->window, plan->cmd_offset,\n"
        "                               YUDI_GMU31_CLK_WRITE_CMD_ROOT_OFF, &value,\n"
        "                               &polls)\n"
        "                  : 1;\n",
    ),
    (
        "W18",
        "name the S5 readback failure a refused write",
        "        return stop_at(r, 5u, YUDI_GMU31_CLK_WRITE_STOP_S5_READBACK);\n",
        "        return stop_at(r, 5u, YUDI_GMU31_CLK_WRITE_STOP_WRITE);\n",
    ),
    (
        "W19",
        "name a channel that turned off after its request a poll timeout",
        "            return stop_at(r, 4u,\n"
        "                           YUDI_GMU31_CLK_WRITE_STOP_BRANCH_CLK_DIS_AFTER);\n",
        "            return stop_at(r, 4u,\n"
        "                           YUDI_GMU31_CLK_WRITE_STOP_BRANCH_TIMEOUT);\n",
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
    with tempfile.TemporaryDirectory(prefix="yudi-clock-write-mut-") as tmp:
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
