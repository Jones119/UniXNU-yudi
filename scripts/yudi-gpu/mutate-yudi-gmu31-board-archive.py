#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the stage31/stage32 board archive entry contract.

Each mutation is a single textual edit to yudi_gmu31_board_archive.c. The host
negative tests must fail for every mutant; a surviving mutant means an entry
guard is untested. No device access and no kernel build.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-gmu31-board-archive.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
TARGET = "yudi_gmu31_board_archive.c"

SOURCES = [
    "test_yudi_gmu31_board_archive.c",
    "yudi_gmu31_board_archive.c",
    "yudi_gmu31_gate.c",
    "yudi_gmu31_xnu.c",
    "yudi_gmu_evidence_source.c",
    "yudi_gmu_log31.c",
    "yudi_icc_release_source.c",
    "yudi_icc_lease.c",
    "yudi_hfi_contract.c",
    "yudi_hfi.c",
]

MUTATIONS = [
    (
        "M01",
        "accept non-exact boot-arg value",
        "    if (g_archive_backend.boot_arg_enabled(g_archive_backend.cookie) != 1)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_DISABLED;\n",
        "    if (g_archive_backend.boot_arg_enabled(g_archive_backend.cookie) == 0)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_DISABLED;\n",
    ),
    (
        "M02",
        "skip boot-arg entry refusal",
        "    if (g_archive_backend.boot_arg_enabled(g_archive_backend.cookie) != 1)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_DISABLED;\n",
        "",
    ),
    (
        "M03",
        "skip stage31 prepared check",
        "    if (backend->platform_prepared(backend->cookie) != 1) {\n"
        "        g_archive_state.phase = ARCHIVE_PHASE_STAGE31_RETAINED;\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED;\n"
        "    }\n",
        "",
    ),
    (
        "M04",
        "do not retain failed stage31 attempt",
        "    /* Retain before the first callback/gate call: any failure below or any\n"
        "     * re-entrant call is terminal and can never be retried. */\n"
        "    g_archive_state.phase = ARCHIVE_PHASE_STAGE31_RETAINED;\n",
        "    g_archive_state.phase = ARCHIVE_PHASE_IDLE;\n",
    ),
    (
        "M05",
        "allow retry after retained stage31",
        "    if (g_archive_state.phase != ARCHIVE_PHASE_IDLE)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_RETAINED;\n",
        "",
    ),
    (
        "M06",
        "flatten gate error mapping",
        "    case YUDI_GMU31_GATE_ERR_MAPPING:\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_GATE_MAPPING;\n",
        "    case YUDI_GMU31_GATE_ERR_MAPPING:\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_GATE_LOCAL;\n",
    ),
    (
        "M07",
        "skip ticket_prepare outcome mapping",
        "    rc = ops->ticket_prepare(request, &ticket, &result);\n"
        "    if (rc != YUDI_GMU31_GATE_OK) return archive_map_gate_error(rc);\n",
        "    rc = ops->ticket_prepare(request, &ticket, &result);\n"
        "    (void)rc;\n",
    ),
    (
        "M08",
        "use fixed FW_INIT result instead of gate result",
        "        rc = yudi_hfi_contract_stage31_release(&hfi, 0u,\n"
        "                                               result.fw_init_result);\n",
        "        rc = yudi_hfi_contract_stage31_release(&hfi, 0u, 0x100u);\n",
    ),
    (
        "M09",
        "skip stage32 order check",
        "    if (g_archive_state.phase == ARCHIVE_PHASE_IDLE) {\n"
        "        /* stage32 before successful stage31 is a retained order violation. */\n"
        "        g_archive_state.phase = ARCHIVE_PHASE_STAGE32_RETAINED;\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_ORDER;\n"
        "    }\n",
        "",
    ),
    (
        "M10",
        "skip stage32 session comparison",
        "    if (!archive_same(input.session, g_archive_state.session,\n"
        "                      YUDI_GMU31_ARCHIVE_SESSION_BYTES))\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_SESSION;\n",
        "    if (!archive_same(input.session, input.session,\n"
        "                      YUDI_GMU31_ARCHIVE_SESSION_BYTES))\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_SESSION;\n",
    ),
    (
        "M11",
        "skip stage32 digest comparison",
        "    if (!input.stage31_digest ||\n"
        "        input.stage31_digest != g_archive_state.stage31_digest)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_DIGEST;\n",
        "",
    ),
    (
        "M12",
        "accept zero stage32 digest wildcard",
        "    if (!input.stage31_digest ||\n"
        "        input.stage31_digest != g_archive_state.stage31_digest)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_DIGEST;\n",
        "    if (input.stage31_digest &&\n"
        "        input.stage31_digest != g_archive_state.stage31_digest)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_DIGEST;\n",
    ),
    (
        "M13",
        "do not retain stage32 mismatch",
        "    g_archive_state.phase = ARCHIVE_PHASE_STAGE32_RETAINED;\n"
        "\n"
        "    archive_zero(&input, sizeof(input));\n",
        "    g_archive_state.phase = ARCHIVE_PHASE_STAGE31_DONE;\n"
        "\n"
        "    archive_zero(&input, sizeof(input));\n",
    ),
    (
        "M14",
        "skip stage32 duplicate check",
        "    if (g_archive_state.phase == ARCHIVE_PHASE_STAGE32_DONE)\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_REPEAT;\n",
        "",
    ),
    (
        "M15",
        "skip stage32 prepared check",
        "    if (backend->platform_prepared(backend->cookie) != 1) {\n"
        "        g_archive_state.phase = ARCHIVE_PHASE_STAGE32_RETAINED;\n"
        "        return YUDI_GMU31_ARCHIVE_ERR_NOT_PREPARED;\n"
        "    }\n",
        "",
    ),
    (
        "M16",
        "ignore observed HFI status",
        "            &hfi, 1u, input.session, input.stage31_digest, &input.table,\n"
        "            input.table_iova, input.extent_bytes, input.hfi_status);\n",
        "            &hfi, 1u, input.session, input.stage31_digest, &input.table,\n"
        "            input.table_iova, input.extent_bytes, 1u);\n",
    ),
    (
        "M17",
        "treat missing backend as success",
        "    if (!g_archive_has_backend) return YUDI_GMU31_ARCHIVE_ERR_UNSUPPORTED;\n",
        "    if (!g_archive_has_backend) return YUDI_GMU31_ARCHIVE_OK;\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    target = os.path.join(HERE, TARGET)
    with open(target, "r", encoding="utf-8") as handle:
        original = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-gmu31-archive-mut-") as tmp:
        for ident, description, old, new in MUTATIONS:
            count = original.count(old)
            if count != 1:
                print(f"{ident}: BAD MUTATION anchor count={count}", file=sys.stderr)
                return 2
            mutated = original.replace(old, new, 1)
            mutated_path = os.path.join(tmp, TARGET)
            with open(mutated_path, "w", encoding="utf-8") as handle:
                handle.write(mutated)
            sources = [
                os.path.join(tmp, TARGET) if name == TARGET else os.path.join(HERE, name)
                for name in SOURCES
            ]
            binary = os.path.join(tmp, f"mutant-{ident}")
            compile_cmd = cc + [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all",
                "-fno-omit-frame-pointer",
                "-DYUDI_IRS_TRUSTED_PLATFORM",
                "-DYUDI_IRS_HOST_TEST_READINESS",
                "-DYUDI_GMU31_ARCHIVE_HOST_TEST",
                "-I", HERE,
                "-I", os.path.join(ROOT, "scripts"),
            ] + sources + ["-o", binary]
            compiled = subprocess.run(compile_cmd, capture_output=True, text=True)
            if compiled.returncode != 0:
                print(f"{ident} ({description}): COMPILE_FAIL rc={compiled.returncode}")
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
