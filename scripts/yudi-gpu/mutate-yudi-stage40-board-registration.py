#!/usr/bin/env python3
"""Mutation check for the stage40 read-only census board registration.

Each mutation is one textual edit to a stage40 board/platform/mmio source file.
The host tests must fail for every mutant; a surviving mutant means a guard is
untested. No device access and no kernel build.

Usage:
    CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-stage40-board-registration.py
"""
import os
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

SOURCES = [
    "test_yudi_stage40_board_archive.c",
    "yudi_stage40_board_archive.c",
    "yudi_stage40_platform.c",
    "yudi_stage40_mmio.c",
    "yudi_icc.c",
    "yudi_cmd_db.c",
    "yudi_cx_power.c",
]

BOARD = "yudi_stage40_board_archive.c"
PLATFORM = "yudi_stage40_platform.c"
MMIO = "yudi_stage40_mmio.c"
ADAPTER = "yudi_stage40_census_adapter.c"
JSONL = "yudi_icc_census_jsonl.c"

ADAPTER_SOURCES = [
    "yudi_stage40_census_adapter.c",
    "yudi_icc_census_jsonl.c",
    "yudi_icc_census_core.c",
    "yudi_rpmh_platform.c",
    "yudi_icc_census.c",
    "yudi_icc_sampler.c",
    "yudi_icc.c",
    "yudi_cmd_db.c",
    "yudi_cx_power.c",
    "yudi_session_id.c",
    "yudi_stage40_platform.c",
    "yudi_stage40_mmio.c",
    "test_yudi_stage40_census_adapter.c",
]
ADAPTER_PROFILES = (
    "success", "total7", "total6", "reverse", "readfail_hw",
    "readfail_mid", "write", "sinkfail_geometry", "sinkfail_tcs",
    "sinkfail_cmd", "sinkfail_summary", "badsession",
)

MUTATIONS = [
    (
        "B01",
        "accept non-exact boot-arg value",
        BOARD,
        "        if (backend->boot_arg_enabled(backend->cookie) != 1) {\n"
        "            g_board_state.phase = BOARD_PHASE_DISABLED;\n"
        "            return YUDI_STAGE40_BOARD_ERR_DISABLED;\n"
        "        }\n",
        "        if (backend->boot_arg_enabled(backend->cookie) == 0) {\n"
        "            g_board_state.phase = BOARD_PHASE_DISABLED;\n"
        "            return YUDI_STAGE40_BOARD_ERR_DISABLED;\n"
        "        }\n",
    ),
    (
        "B02",
        "skip boot-arg refusal / gate",
        BOARD,
        "        if (backend->boot_arg_enabled(backend->cookie) != 1) {\n"
        "            g_board_state.phase = BOARD_PHASE_DISABLED;\n"
        "            return YUDI_STAGE40_BOARD_ERR_DISABLED;\n"
        "        }\n",
        "        (void)backend->boot_arg_enabled(backend->cookie);\n",
    ),
    (
        "B03",
        "skip geometry validation refusal code",
        BOARD,
        "    if (yudi_stage40_geometry_validate(&geometry) != YUDI_STAGE40_OK) {\n"
        "        g_board_state.phase = BOARD_PHASE_RETAINED;\n"
        "        backend->platform_release(backend->cookie);\n"
        "        return YUDI_STAGE40_BOARD_ERR_GEOMETRY;\n"
        "    }\n",
        "    if (yudi_stage40_geometry_validate(&geometry) != YUDI_STAGE40_OK) {\n"
        "        g_board_state.phase = BOARD_PHASE_RETAINED;\n"
        "        return YUDI_STAGE40_BOARD_ERR_GEOMETRY;\n"
        "    }\n",
    ),
    (
        "B04",
        "do not retain failed census attempt",
        BOARD,
        "    if (rc != 0) {\n"
        "        g_board_state.phase = BOARD_PHASE_RETAINED;\n"
        "        backend->platform_release(backend->cookie);\n"
        "        return YUDI_STAGE40_BOARD_ERR_CENSUS;\n"
        "    }\n",
        "    if (rc != 0) {\n"
        "        g_board_state.phase = BOARD_PHASE_DONE;\n"
        "        backend->platform_release(backend->cookie);\n"
        "        return YUDI_STAGE40_BOARD_ERR_CENSUS;\n"
        "    }\n",
    ),
    (
        "B05",
        "ignore census failure",
        BOARD,
        "    rc = backend->census_run(backend->cookie, &geometry, &read_ops);\n"
        "    yudi_stage40_mmio_close(&mmio);\n"
        "    if (rc != 0) {\n",
        "    rc = backend->census_run(backend->cookie, &geometry, &read_ops);\n"
        "    yudi_stage40_mmio_close(&mmio);\n"
        "    if (0) {\n",
    ),
    (
        "B06",
        "allow repeat after completed entry",
        BOARD,
        "    } else if (g_board_state.phase == BOARD_PHASE_DONE) {\n"
        "        return YUDI_STAGE40_BOARD_ERR_REPEAT;\n"
        "    } else {\n",
        "    } else if (g_board_state.phase == BOARD_PHASE_DONE) {\n"
        "        g_board_state.phase = BOARD_PHASE_IDLE;\n"
        "    } else {\n",
    ),
    (
        "B07",
        "allow duplicate/out-of-order backend registration",
        BOARD,
        "    if (g_board_has_backend || g_board_state.phase != BOARD_PHASE_IDLE)\n"
        "        return YUDI_STAGE40_BOARD_ERR_ORDER;\n",
        "    if (0)\n"
        "        return YUDI_STAGE40_BOARD_ERR_ORDER;\n",
    ),
    (
        "B08",
        "accept malformed backend registration",
        BOARD,
        "    if (!backend_valid(backend)) return YUDI_STAGE40_BOARD_ERR_BACKEND;\n",
        "    if (0) return YUDI_STAGE40_BOARD_ERR_BACKEND;\n",
    ),
    (
        "B09",
        "treat missing provider as backend error instead of unsupported",
        BOARD,
        "        if (!yudi_stage40_xnu_platform_backend) {\n"
        "            return YUDI_STAGE40_BOARD_ERR_UNSUPPORTED;\n"
        "        }\n",
        "        if (!yudi_stage40_xnu_platform_backend) {\n"
        "            return YUDI_STAGE40_BOARD_ERR_BACKEND;\n"
        "        }\n",
    ),
    (
        "B10",
        "skip map-open failure mapping/retain",
        BOARD,
        "    if (rc != YUDI_STAGE40_OK) {\n"
        "        g_board_state.phase = BOARD_PHASE_RETAINED;\n"
        "        backend->platform_release(backend->cookie);\n"
        "        return rc == YUDI_STAGE40_ERR_GEOMETRY\n"
        "            ? YUDI_STAGE40_BOARD_ERR_GEOMETRY\n"
        "            : YUDI_STAGE40_BOARD_ERR_MMIO;\n"
        "    }\n",
        "    if (rc != YUDI_STAGE40_OK) {\n"
        "        g_board_state.phase = BOARD_PHASE_RETAINED;\n"
        "        backend->platform_release(backend->cookie);\n"
        "        return YUDI_STAGE40_BOARD_ERR_GEOMETRY;\n"
        "    }\n",
    ),
    (
        "P01",
        "accept mismatched derived total_tcs field",
        PLATFORM,
        "    if (geometry->total_tcs != parsed.total_tcs) return 0;\n",
        "",
    ),
    (
        "P02",
        "accept unaligned command-db window base",
        PLATFORM,
        "        (geometry->cmd_db_base & 0xfffu) != 0u ||\n",
        "",
    ),
    (
        "P03",
        "accept DRV window outside controller",
        PLATFORM,
        "    if (!range_in64(geometry->drv_window_base, geometry->drv_window_size,\n"
        "                    geometry->controller_base, geometry->controller_size))\n"
        "        return 0;\n",
        "    (void)range_in64(geometry->drv_window_base, geometry->drv_window_size,\n"
        "                    geometry->controller_base, geometry->controller_size);\n",
    ),
    (
        "P04",
        "accept TCS region overflowing DRV window",
        PLATFORM,
        "    if ((uint64_t)last + 4u > (uint64_t)geometry->drv_window_size) return 0;\n",
        "",
    ),
    (
        "P05",
        "accept illegal TCS index in offset helper",
        PLATFORM,
        "    if (tcs >= geometry->total_tcs) return YUDI_STAGE40_ERR_TCS;\n",
        "",
    ),
    (
        "P06",
        "ignore FDT RSC match index selector",
        PLATFORM,
        "        if (match == selector->rsc_match_index) {\n",
        "        if (match == 0u) {\n",
    ),
    (
        "P07",
        "ignore FDT bcm_voter wait mask",
        PLATFORM,
        "                    node->wait_mask = read_be32(value);\n",
        "                    node->wait_mask = YUDI_STAGE40_RSC_DEFAULT_WAIT_MASK;\n",
    ),
    (
        "P09",
        "accept oversized command-db window",
        PLATFORM,
        "    if (geometry->cmd_db_size > YUDI_STAGE40_MAX_CMD_DB_SIZE)\n"
        "        return 0;\n",
        "",
    ),
    (
        "P10",
        "accept command-db window crossing 32-bit address bound",
        PLATFORM,
        "    if ((uint64_t)geometry->cmd_db_base +\n"
        "            (uint64_t)geometry->cmd_db_size > 0x100000000ull)\n"
        "        return 0;\n",
        "",
    ),
    (
        "P08",
        "accept unaligned TCS offset",
        PLATFORM,
        "    if ((geometry->tcs_offset & 3u) != 0u ||\n"
        "        geometry->tcs_offset >= geometry->drv_window_size)\n"
        "        return 0;\n",
        "    if (geometry->tcs_offset >= geometry->drv_window_size)\n"
        "        return 0;\n",
    ),
    (
        "M01",
        "allow write attempt instead of BLOCKED",
        MMIO,
        "    return YUDI_STAGE40_ERR_WRITE_BLOCKED;\n",
        "    return YUDI_STAGE40_OK;\n",
    ),
    (
        "M02",
        "publish callback garbage on failed read",
        MMIO,
        "    if (mmio->map.read32(mmio->map.ctx, window, offset, &tmp) != 0)\n"
        "        return YUDI_STAGE40_ERR_MMIO;\n"
        "    *value = tmp;\n",
        "    if (mmio->map.read32(mmio->map.ctx, window, offset, value) != 0)\n"
        "        return YUDI_STAGE40_ERR_MMIO;\n"
        "    *value = tmp;\n",
    ),
    (
        "M03",
        "do not unmap first window when second map fails",
        MMIO,
        "            for (unsigned prior = 0; prior < window; ++prior) {\n"
        "                if (mmio->open_mask & (1u << prior))\n"
        "                    mmio->map.unmap(mmio->map.ctx, prior);\n"
        "            }\n",
        "",
    ),
    (
        "M04",
        "skip read bounds check",
        MMIO,
        "    if ((uint64_t)offset + 4u > (uint64_t)size)\n"
        "        return YUDI_STAGE40_ERR_MMIO;\n",
        "    (void)size;\n",
    ),
    (
        "M05",
        "skip read alignment check",
        MMIO,
        "    if ((offset & 3u) != 0u) return YUDI_STAGE40_ERR_MMIO;\n",
        "",
    ),
    (
        "M06",
        "zero output before read failure",
        MMIO,
        "    if (!mmio || !value) return YUDI_STAGE40_ERR_INPUT;\n",
        "    if (!mmio || !value) return YUDI_STAGE40_ERR_INPUT;\n"
        "    *value = 0;\n",
    ),
    (
        "A01",
        "prefetch command-db before pre-geometry TCS profile validation",
        ADAPTER,
        "    for (uint32_t i = 0; i < desc->tcs_count; ++i)\n"
        "        if (desc->tcs_ids[i] != i) return 0;\n",
        "",
    ),
    (
        "A02",
        "publish read_ops garbage on failed platform read",
        ADAPTER,
        "    if (rc == YUDI_STAGE40_OK) {\n"
        "        *value = observed;\n"
        "        return YUDI_RPMH_PLATFORM_READ_OK;\n"
        "    }\n",
        "    if (1) {\n"
        "        *value = observed;\n"
        "        return YUDI_RPMH_PLATFORM_READ_OK;\n"
        "    }\n",
    ),
    (
        "A03",
        "derive descriptor tcs_count from parsed cells instead of 8-profile",
        ADAPTER,
        "    desc->tcs_count = YUDI_ICC_CENSUS_CORE_PROFILE_TCS;\n",
        "    desc->tcs_count = geometry->total_tcs;\n",
    ),
    (
        "A04",
        "ignore summary sink failure",
        ADAPTER,
        "    if (sink_should_fail(\"summary\", summary->seq)) return -1;\n",
        "    if (0) return -1;\n",
    ),
    (
        "A05",
        "treat geometry sink failure as success",
        ADAPTER,
        "    if (sink_should_fail(\"geometry\", record->seq)) return -1;\n",
        "    if (sink_should_fail(\"geometry\", record->seq)) return 0;\n",
    ),
    (
        "A06",
        "start core sequence at 6 instead of 7 after prefix",
        ADAPTER,
        "    core.next_sequence = 7u;\n",
        "    core.next_sequence = 6u;\n",
    ),
    (
        "A07",
        "always emit summary rc as zero",
        ADAPTER,
        "        sink_ctx->session, summary->seq, summary->rc, summary->tcs_records,\n",
        "        sink_ctx->session, summary->seq, 0, summary->tcs_records,\n",
    ),
    (
        "A08",
        "emit failed hardware reads as numeric zero instead of null",
        JSONL,
        "    if (status == YUDI_IS_READ_OK) IOLog(\"%u\", value);\n",
        "    if (status == YUDI_IS_READ_OK || 1) IOLog(\"%u\", value);\n",
    ),
]


def main() -> int:
    cc = shlex.split(os.environ.get("CC", "clang"))
    originals = {}
    for name in (BOARD, PLATFORM, MMIO, ADAPTER, JSONL):
        with open(os.path.join(HERE, name), "r", encoding="utf-8") as handle:
            originals[name] = handle.read()

    survived = []
    killed = 0
    with tempfile.TemporaryDirectory(prefix="yudi-stage40-board-mut-") as tmp:
        for ident, description, target, old, new in MUTATIONS:
            count = originals[target].count(old)
            if count != 1:
                print(f"{ident}: BAD MUTATION anchor count={count}",
                      file=sys.stderr)
                return 2
            adapter_mutation = target in (ADAPTER, JSONL)
            group = ((ADAPTER, JSONL) if adapter_mutation
                     else (BOARD, PLATFORM, MMIO))
            for name in group:
                text = originals[name]
                if name == target:
                    text = text.replace(old, new, 1)
                with open(os.path.join(tmp, name), "w", encoding="utf-8") as h:
                    h.write(text)
            if adapter_mutation:
                sources = [
                    os.path.join(tmp, name) if name in group
                    else os.path.join(HERE, name)
                    for name in ADAPTER_SOURCES
                ]
                flags = ["-DYUDI_STAGE40_CENSUS_ADAPTER_HOST_TEST"]
            else:
                sources = [
                    os.path.join(tmp, name) if name in group
                    else os.path.join(HERE, name)
                    for name in SOURCES
                ]
                flags = ["-DYUDI_STAGE40_BOARD_HOST_TEST"]
            binary = os.path.join(tmp, f"mutant-{ident}")
            compile_cmd = cc + [
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=undefined",
                "-fno-sanitize-recover=all",
                "-fno-omit-frame-pointer",
            ] + flags + [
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
            if adapter_mutation:
                killed_mutant = False
                for profile in ADAPTER_PROFILES:
                    run = subprocess.run([binary, profile],
                                         capture_output=True, text=True)
                    if run.returncode != 0:
                        killed_mutant = True
                        break
            else:
                run = subprocess.run([binary], capture_output=True, text=True)
                killed_mutant = run.returncode != 0
            if killed_mutant:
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
