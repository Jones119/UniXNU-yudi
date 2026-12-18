#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation checks for the platform MMIO contract and stage40 census core.

Each mutation is a single textual edit to yudi_rpmh_platform.c or
yudi_icc_census_core.c. Both host test binaries must fail (or fail to build)
for every mutant. No device access, no real MMIO.

Usage:
    CC="python3 -m ziglang cc" python3 scripts/yudi-gpu/mutate-yudi-icc-census-core.py
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = [
    "yudi_rpmh_platform.c", "yudi_rpmh_platform.h",
    "yudi_icc_census_core.c", "yudi_icc_census_core.h",
    "yudi_icc_census.c", "yudi_icc_census.h",
    "yudi_icc.c", "yudi_icc.h",
    "yudi_icc_sampler.c", "yudi_icc_sampler.h",
    "yudi_cmd_db.c", "yudi_cmd_db.h",
    "yudi_cx_power.c", "yudi_cx_power.h",
    "yudi_session_id.c", "yudi_session_id.h",
    "test_yudi_rpmh_platform.c", "test_yudi_icc_census_core.c",
]

MUTATIONS = [
    ("P01", "yudi_rpmh_platform.c", "accept malformed ops ABI",
     "    if (ops->struct_version != YUDI_RPMH_PLATFORM_ABI_VERSION ||\n"
     "        ops->struct_size != (uint32_t)sizeof(*ops))\n"
     "        return YUDI_RPMH_PLATFORM_ERR_OPS;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_OPS;\n"),
    ("P02", "yudi_rpmh_platform.c", "accept missing read32 callback",
     "    if (!ops->read32) return YUDI_RPMH_PLATFORM_ERR_OPS;\n",
     "    /* missing read32 accepted */\n"),
    ("P03", "yudi_rpmh_platform.c", "accept out-of-range TCS id",
     "        if (id >= 32u) return YUDI_RPMH_PLATFORM_ERR_TCS;\n",
     "        if (0) return YUDI_RPMH_PLATFORM_ERR_TCS;\n"),
    ("P04", "yudi_rpmh_platform.c", "accept duplicate TCS ids",
     "        if (seen & bit) return YUDI_RPMH_PLATFORM_ERR_TCS;\n",
     "        if (0) return YUDI_RPMH_PLATFORM_ERR_TCS;\n"),
    ("P05", "yudi_rpmh_platform.c", "accept zero/unaligned TCS stride",
     "    if (!desc->tcs_stride || (desc->tcs_stride & 3u))\n"
     "        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;\n"),
    ("P06", "yudi_rpmh_platform.c", "accept unaligned descriptor offsets",
     "    if ((desc->drv_base & 3u) || (desc->tcs_offset & 3u) ||\n"
     "        (desc->hw_config_offset & 3u))\n"
     "        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;\n"),
    ("P07", "yudi_rpmh_platform.c", "drop read offset bounds check",
     "    if ((offset & 3u) != 0u ||\n"
     "        !range_fits(offset, 4u, desc->window_size))\n"
     "        return YUDI_RPMH_PLATFORM_ERR_BOUNDS;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_BOUNDS;\n"),
    ("P08", "yudi_rpmh_platform.c", "classify read timeout as IO",
     "    if (rc == YUDI_RPMH_PLATFORM_READ_ERR_TIMEOUT)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_TIMEOUT;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_TIMEOUT;\n"),
    ("P09", "yudi_rpmh_platform.c", "classify partial read as IO",
     "    if (rc == YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_PARTIAL;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_PARTIAL;\n"),
    ("P10", "yudi_rpmh_platform.c", "treat partial read as success",
     "    if (rc == YUDI_RPMH_PLATFORM_READ_OK) {\n",
     "    if (rc == YUDI_RPMH_PLATFORM_READ_OK ||\n"
     "        rc == YUDI_RPMH_PLATFORM_READ_ERR_PARTIAL) {\n"),
    ("P11", "yudi_rpmh_platform.c", "allow write request",
     "    return YUDI_RPMH_PLATFORM_ERR_BLOCKED;\n",
     "    return YUDI_RPMH_PLATFORM_OK;\n"),
    ("P12", "yudi_rpmh_platform.c", "accept malformed command-db header",
     "    rc = yudi_cmd_db_init(&db, bytes, len);\n"
     "    if (rc != 0) return YUDI_RPMH_PLATFORM_ERR_CMDB;\n",
     "    rc = yudi_cmd_db_init(&db, bytes, len);\n"
     "    if (0) return YUDI_RPMH_PLATFORM_ERR_CMDB;\n"),
    ("P13", "yudi_rpmh_platform.c", "fail to count BCM command-db entries",
     "            if (entry.slave == YUDI_CMD_DB_BCM) ++bcm_count;\n",
     "            if (entry.slave == YUDI_CMD_DB_BCM) ++entry_count;\n"),
    ("P14", "yudi_rpmh_platform.c", "accept stride shorter than full TCS block",
     "    if (desc->tcs_stride < tcs_block_bytes())\n"
     "        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;\n",
     "    if (0)\n"
     "        return YUDI_RPMH_PLATFORM_ERR_GEOMETRY;\n"),

    ("C01", "yudi_icc_census_core.c", "accept zero boot session as bound",
     "    if (session_is_zero(boot_session))\n"
     "        return emit_summary(core, sink, sink_ctx, &summary,\n"
     "                            YUDI_ICC_CENSUS_CORE_ERR_INPUT);\n",
     "    if (0)\n"
     "        return emit_summary(core, sink, sink_ctx, &summary,\n"
     "                            YUDI_ICC_CENSUS_CORE_ERR_INPUT);\n"),
    ("C02", "yudi_icc_census_core.c", "accept display/non-apps geometry",
     "    if (desc->rsc_domain != YUDI_ICC_CENSUS_RSC_APPS ||\n"
     "        desc->voter_index != 0u)\n"
     "        return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;\n",
     "    if (0)\n"
     "        return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;\n"),
    ("C03", "yudi_icc_census_core.c", "ignore malformed command-db",
     "    if (rc != YUDI_RPMH_PLATFORM_OK) {\n"
     "        summary.cmd_db_valid = 0u;\n"
     "        return emit_summary(core, sink, sink_ctx, &summary,\n"
     "                            YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);\n"
     "    }\n",
     "    if (0) {\n"
     "        summary.cmd_db_valid = 0u;\n"
     "        return emit_summary(core, sink, sink_ctx, &summary,\n"
     "                            YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY);\n"
     "    }\n"),
    ("C04", "yudi_icc_census_core.c", "ignore HW_CONFIG read failure",
     "    if (rc != 0) {\n"
     "        ++core->read_errors;\n",
     "    if (0) {\n"
     "        ++core->read_errors;\n"),
    ("C05", "yudi_icc_census_core.c", "drop TCS read error accounting",
     "        core->read_errors += tcs_read_errors(&tr);\n",
     "        core->read_errors += 0u;\n"),
    ("C06", "yudi_icc_census_core.c", "publish masks on partial reads",
     "        if (tcs_read_ok && !cmd_read_failed &&\n"
     "            emitted_cmds == YUDI_ICC_CENSUS_CORE_SLOTS) {\n",
     "        if (1) {\n"),
    ("C07", "yudi_icc_census_core.c", "classify timeout read as IO",
     "    if (rc == YUDI_RPMH_PLATFORM_ERR_TIMEOUT) ++core->timeout_reads;\n",
     "    if (0) ++core->timeout_reads;\n"),
    ("C08", "yudi_icc_census_core.c", "failed read reported as READ_OK",
     "    *status = YUDI_IS_READ_ERROR;\n",
     "    *status = YUDI_IS_READ_OK;\n"),
    ("C09", "yudi_icc_census_core.c", "continue after read failure",
     "        if (core->read_failed) break;\n",
     "        if (0) break;\n"),
    ("C10", "yudi_icc_census_core.c", "skip total_tcs=8 profile match",
     "    if (parsed->total_tcs != YUDI_ICC_CENSUS_CORE_PROFILE_TCS ||\n",
     "    if (0 ||\n"),
    ("C11", "yudi_icc_census_core.c", "claim no unknown writers",
     "    s->unknown_writers = YUDI_ICC_CENSUS_UNKNOWN;\n",
     "    s->unknown_writers = YUDI_ICC_CENSUS_NO_UNKNOWN_WRITERS;\n"),
    ("C12", "yudi_icc_census_core.c", "claim floor runtime evidence",
     "    s->floor_evidence = YUDI_ICC_CENSUS_NOT_ATTEMPTED;\n",
     "    s->floor_evidence = YUDI_ICC_CENSUS_FLOOR_RUNTIME_OBSERVED;\n"),
    ("C13", "yudi_icc_census_core.c", "claim commit eligibility",
     "    s->commit_eligible = 0u;\n",
     "    s->commit_eligible = 1u;\n"),
    ("C14", "yudi_icc_census_core.c", "claim RSC generation valid",
     "    s->rsc_generation_valid = 0u;\n",
     "    s->rsc_generation_valid = YUDI_ICC_CENSUS_OBSERVED;\n"),
    ("C15", "yudi_icc_census_core.c", "allow write request",
     "    return YUDI_ICC_CENSUS_CORE_ERR_BLOCKED;\n",
     "    return YUDI_ICC_CENSUS_CORE_OK;\n"),
    ("C16", "yudi_icc_census_core.c", "silently ignore blocked write count",
     "    ++core->write_requests_blocked;\n",
     "    /* blocked write not counted */\n"),
    ("C17", "yudi_icc_census_core.c", "mark census not read-only",
     "    s->read_only = 1u;\n",
     "    s->read_only = 0u;\n"),
    ("C18", "yudi_icc_census_core.c", "bind zero session",
     "    s->bound = session_is_zero(boot_session) ? 0u : 1u;\n",
     "    s->bound = 1u;\n"),
    ("C19", "yudi_icc_census_core.c", "ignore sequence overflow flag",
     "    if (!seq) core->seq_overflow = 1u;\n",
     "    if (0) core->seq_overflow = 1u;\n"),
    ("C20", "yudi_icc_census_core.c", "ignore sink failure",
     "            if (sink->cmd(sink_ctx, &commands[slot]) != 0)\n"
     "                return YUDI_ICC_CENSUS_CORE_ERR_INPUT;\n",
     "            if (0)\n"
     "                return YUDI_ICC_CENSUS_CORE_ERR_INPUT;\n"),
    ("C21", "yudi_icc_census_core.c", "skip descriptor tcs_count=8 match",
     "    if (desc->tcs_count != YUDI_ICC_CENSUS_CORE_PROFILE_TCS)\n",
     "    if (0)\n"),
    ("C22", "yudi_icc_census_core.c", "accept non-sequential TCS ids",
     "        if (desc->tcs_ids[i] != i)\n"
     "            return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;\n",
     "        if (0)\n"
     "            return YUDI_ICC_CENSUS_CORE_ERR_GEOMETRY;\n"),
    ("C23", "yudi_icc_census_core.c", "drop explicit geometry callback",
     "    if (sink->geometry(sink_ctx, geometry) != 0)\n"
     "        return YUDI_ICC_CENSUS_CORE_ERR_INPUT;\n",
     "    if (0)\n"
     "        return YUDI_ICC_CENSUS_CORE_ERR_INPUT;\n"),
    ("C24", "yudi_icc_census_core.c", "emit geometry with previous sequence",
     "    geometry->seq = seq;\n",
     "    geometry->seq = core->next_sequence ? core->next_sequence - 1u : 0u;\n"),
    ("C25", "yudi_icc_census_core.c", "omit geometry on HW_CONFIG failure",
     "        rc = emit_geometry(core, sink, sink_ctx, &summary.geometry);\n"
     "        if (rc != YUDI_ICC_CENSUS_CORE_OK) return rc;\n"
     "        return emit_summary(core, sink, sink_ctx, &summary,\n"
     "                            YUDI_ICC_CENSUS_CORE_ERR_READ);\n",
     "        return emit_summary(core, sink, sink_ctx, &summary,\n"
     "                            YUDI_ICC_CENSUS_CORE_ERR_READ);\n"),
]


def run(cmd, cwd=None, timeout=180):
    return subprocess.run(
        cmd, cwd=cwd, timeout=timeout, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )


def compile_and_run(compiler, work, binary_name, sources):
    binary = os.path.join(work, binary_name)
    build = run(shlex.split(compiler) + [
        "-std=c11", "-O0", "-UNDEBUG", "-I", work,
    ] + [os.path.join(work, s) for s in sources] + ["-o", binary])
    if build.returncode != 0:
        return False, "compile"
    outcome = run([binary], cwd=work)
    return outcome.returncode == 0, "test"


def main():
    compiler = os.environ.get("CC", "clang")
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-stage40-mut-")
    platform_sources = [
        "test_yudi_rpmh_platform.c", "yudi_rpmh_platform.c", "yudi_cmd_db.c",
    ]
    core_sources = [
        "test_yudi_icc_census_core.c", "yudi_icc_census_core.c",
        "yudi_rpmh_platform.c", "yudi_icc_census.c", "yudi_icc.c",
        "yudi_icc_sampler.c", "yudi_cmd_db.c", "yudi_cx_power.c",
    ]
    try:
        for ident, filename, description, old, new in MUTATIONS:
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for name in FILES:
                shutil.copy(os.path.join(HERE, name),
                            os.path.join(work, name))
            source_path = os.path.join(work, filename)
            with open(source_path, "r", encoding="utf-8") as handle:
                source = handle.read()
            if source.count(old) != 1:
                failures.append((ident, "NOT_APPLIED", description))
                print("%s NOT_APPLIED: %s" % (ident, description))
                continue
            with open(source_path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))
            p_ok, p_how = compile_and_run(compiler, work, "platform",
                                          platform_sources)
            c_ok, c_how = compile_and_run(compiler, work, "core",
                                          core_sources)
            if not p_ok or not c_ok:
                why = "compile" if "compile" in (p_how, c_how) else "test"
                print("%s killed (%s): %s" % (ident, why, description))
            else:
                print("%s SURVIVED: %s" % (ident, description))
                survivors.append((ident, description))
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)

    for ident, status, description in failures:
        print("%s %s: %s" % (ident, status, description), file=sys.stderr)
    total = len(MUTATIONS)
    killed = total - len(survivors) - len(failures)
    print("mutation summary: %d/%d killed, %d survived, %d not applied"
          % (killed, total, len(survivors), len(failures)))
    return 0 if not survivors and not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
