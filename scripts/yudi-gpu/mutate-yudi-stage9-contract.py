#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the stage 9 Metal/presentation offline contracts.

Each mutation is a single textual edit to one module. Every stage 9 C suite is
rebuilt for every mutant, so a guard cannot pass merely because its own test
file stopped linking. A survivor means the boundary has an untested guard.
No device, IOKit object, GPU, Metal, Vulkan or scanout access.

Usage:
    CC="python3 -m ziglang cc" scripts/yudi-gpu/mutate-yudi-stage9-contract.py
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCES = [
    "yudi_stage9_authority.c",
    "yudi_iogpu_abi.c",
    "yudi_turnip_abi.c",
    "yudi_gop_present.c",
    "test_yudi_stage9_authority.c",
    "test_yudi_iogpu_abi.c",
    "test_yudi_turnip_abi.c",
    "test_yudi_gop_present.c",
] + sorted(name for name in os.listdir(HERE) if name.endswith(".h"))
AUTH = ["yudi_stage9_authority.c"]
SUITES = [
    ("authority", ["test_yudi_stage9_authority.c"] + AUTH),
    ("iogpu", ["test_yudi_iogpu_abi.c", "yudi_iogpu_abi.c"] + AUTH),
    ("turnip", ["test_yudi_turnip_abi.c", "yudi_turnip_abi.c"] + AUTH),
    ("gop", ["test_yudi_gop_present.c", "yudi_gop_present.c"] + AUTH),
]

MUTATIONS = [
    (
        "M01",
        "authorization: a second grant widens an armed gate",
        "yudi_stage9_authority.c",
        "    if (gate->granted) return YUDI_STAGE9_ERR_STATE;\n",
        "    if (0) return YUDI_STAGE9_ERR_STATE;\n",
    ),
    (
        "M02",
        "authorization: every domain query reports granted",
        "yudi_stage9_authority.c",
        "    if (!gate->armed || (gate->domains & domain_mask) != domain_mask)\n",
        "    if (0)\n",
    ),
    (
        "M03",
        "authorization: revoke leaves the gate re-armable",
        "yudi_stage9_authority.c",
        "    /* granted stays set: revocation is terminal for this object. */\n"
        "    gate->granted = 1u;\n",
        "    /* granted stays set: revocation is terminal for this object. */\n"
        "    gate->granted = 0u;\n",
    ),
    (
        "M04",
        "authorization: init re-stamps a revoked gate",
        "yudi_stage9_authority.c",
        "    if (gate->magic == YUDI_STAGE9_GATE_MAGIC) return;\n",
        "    if (0) return;\n",
    ),
    (
        "M05",
        "IOGPU: a missing provider still opens the device",
        "yudi_iogpu_abi.c",
        "    if (backend->provider_available(backend->cookie) != 1)\n",
        "    if (0)\n",
    ),
    (
        "M06",
        "IOGPU: a vtable entry mismatch is accepted",
        "yudi_iogpu_abi.c",
        "        abi->vtable_entries != YUDI_IOGPU_PROVIDER_VTABLE_ENTRIES ||\n",
        "        0 ||\n",
    ),
    (
        "M07",
        "IOGPU: a failed client start still publishes a handle",
        "yudi_iogpu_abi.c",
        "    status = device->backend->user_client_start(device->backend->cookie, ref);\n"
        "    if (status != 0) {\n",
        "    status = 0;\n"
        "    if (status != 0) {\n",
    ),
    (
        "M08",
        "IOGPU: any low-16 open type is accepted",
        "yudi_iogpu_abi.c",
        "    if ((open_type & 0xffffu) != YUDI_IOGPU_OPEN_TYPE_CLIENT)\n",
        "    if (0)\n",
    ),
    (
        "M09",
        "IOGPU: a submission fence mismatch is accepted",
        "yudi_iogpu_abi.c",
        "    if (fence == 0u || fence != submission->fence_target) {\n",
        "    if (0) {\n",
    ),
    (
        "M10",
        "IOGPU: completion ignores the observed fence",
        "yudi_iogpu_abi.c",
        "    if (observed_fence == 0u || observed_fence != device->submit_fence)\n",
        "    if (0)\n",
    ),
    (
        "M11",
        "IOGPU: a failed client close is not retained",
        "yudi_iogpu_abi.c",
        "    if (device->backend->user_client_close(device->backend->cookie,\n"
        "                                           client->ref) != 0) {\n"
        "        client->retained = 1u;\n"
        "        device->retained = 1u;\n"
        "        return YUDI_IOGPU_ERR_IO;\n"
        "    }\n",
        "    if (0) {\n"
        "        client->retained = 1u;\n"
        "        device->retained = 1u;\n"
        "        return YUDI_IOGPU_ERR_IO;\n"
        "    }\n",
    ),
    (
        "M12",
        "Turnip: any chip id is accepted",
        "yudi_turnip_abi.c",
        "    if (profile->chip_id != YUDI_TURNIP_CHIP_ID)\n",
        "    if (0)\n",
    ),
    (
        "M13",
        "Turnip: a non-1.x API major is accepted (>=1)",
        "yudi_turnip_abi.c",
        "        turnip_api_major(profile->api_version) != 1u)\n",
        "        turnip_api_major(profile->api_version) >= 1u)\n",
    ),
    (
        "M14",
        "Turnip: an absent driver probe is treated as present",
        "yudi_turnip_abi.c",
        "    if (backend->driver_probe(backend->cookie) != 0) {\n",
        "    if (0) {\n",
    ),
    (
        "M15",
        "GOP: an invalid stride is accepted",
        "yudi_gop_present.c",
        "    if (mode->stride < row_bytes || (mode->stride & 3u) != 0u)\n",
        "    if (mode->stride < row_bytes && (mode->stride & 3u) != 0u)\n",
    ),
    (
        "M16",
        "GOP: a frame may alias the firmware scanout",
        "yudi_gop_present.c",
        "    if (gop_ranges_overlap(frame->address, frame->bytes, mode->address,\n"
        "                           mode->bytes))\n",
        "    if (0)\n",
    ),
    (
        "M17",
        "GOP: a disabled presenter still accepts a frame",
        "yudi_gop_present.c",
        "    if (!presenter->enabled) return YUDI_GOP_ERR_STATE;\n",
        "    if (0) return YUDI_GOP_ERR_STATE;\n",
    ),
    (
        "M18",
        "GOP: a failed copy still publishes a pending frame",
        "yudi_gop_present.c",
        "    if (presenter->backend->copy(presenter->backend->cookie, frame,\n",
        "    if (0 && presenter->backend->copy(presenter->backend->cookie, frame,\n",
    ),
    (
        "M19",
        "GOP: completion accepts a stale sequence",
        "yudi_gop_present.c",
        "    if (sequence != presenter->pending_sequence) return YUDI_GOP_ERR_STALE;\n",
        "    if (0) return YUDI_GOP_ERR_STALE;\n",
    ),
    (
        "M20",
        "GOP: completion ignores a nonzero but wrong GPU fence",
        "yudi_gop_present.c",
        "    if (observed_fence == 0u || observed_fence != presenter->pending_fence)\n",
        "    if (observed_fence == 0u && observed_fence != presenter->pending_fence)\n",
    ),
]


def run(argv, cwd=None):
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def main():
    raw = os.environ.get("CC")
    compiler = "cc" if raw is None else raw
    argv = shlex.split(compiler) if compiler else []
    if not argv or shutil.which(argv[0]) is None:
        # An unset CC means the documented default (cc); an explicitly empty or
        # missing compiler is NOT_RUN, never a traceback and never a pass.
        print("NOT_RUN: no C compiler (%r); stage9 mutations were not executed"
              % compiler, file=sys.stderr)
        return 77
    failures = []
    survivors = []
    compile_failures = []
    killed = []
    temp_root = tempfile.mkdtemp(prefix="yudi-s4-mut-")
    try:
        for ident, description, name, old, new in MUTATIONS:
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for source in SOURCES:
                shutil.copy(os.path.join(HERE, source),
                            os.path.join(work, source))
            path = os.path.join(work, name)
            with open(path, "r", encoding="utf-8") as handle:
                source = handle.read()
            if source.count(old) != 1:
                failures.append((ident, description, "NOT_APPLIED"))
                continue
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))
            mutant_compile_fail = None
            killed_suite = None
            killed_rc = None
            for suite, files in SUITES:
                binary = os.path.join(work, "mutant-" + suite)
                # Build and run inside the mutant directory with absolute
                # source paths: a relative path would compile the unmutated
                # repository source when this script is invoked from the root.
                build = run(argv + [
                    "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=undefined", "-I", work,
                    *[os.path.join(work, entry) for entry in files],
                    "-o", binary,
                ], cwd=work)
                if build.returncode != 0:
                    # A compile failure is NOT a behavioral kill. It usually
                    # means the mutation introduced an unused symbol; report it
                    # and fail the run instead of inflating the killed count.
                    detail = (build.stderr or build.stdout).strip().splitlines()
                    mutant_compile_fail = (
                        suite, detail[-1] if detail else "compiler failed")
                    break
                result = run([binary], cwd=work)
                if result.returncode != 0:
                    killed_suite = suite
                    killed_rc = result.returncode
                    break
            if mutant_compile_fail is not None:
                suite, detail = mutant_compile_fail
                compile_failures.append((ident, description, suite, detail))
                print("COMPILE_FAIL %s %s (%s: %s)"
                      % (ident, description, suite, detail))
            elif killed_suite is not None:
                killed.append((ident, description, killed_suite, killed_rc))
                print("KILLED %s %s (behavior: %s rc=%d)"
                      % (ident, description, killed_suite, killed_rc))
            else:
                survivors.append((ident, description))
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)

    for ident, description, reason in failures:
        print("NOT_APPLIED %s %s (%s)" % (ident, description, reason),
              file=sys.stderr)
    for ident, description, suite, detail in compile_failures:
        print("COMPILE_FAIL %s %s (%s: %s)"
              % (ident, description, suite, detail), file=sys.stderr)
    for ident, description in survivors:
        print("SURVIVED %s %s" % (ident, description), file=sys.stderr)
    print("stage9 mutation result: killed=%d compile_fail=%d survived=%d "
          "not_applied=%d total=%d"
          % (len(killed), len(compile_failures), len(survivors),
             len(failures), len(MUTATIONS)))
    if failures or survivors or compile_failures:
        print("FAIL: every mutant must compile and fail a behavior test",
              file=sys.stderr)
        return 1
    print("PASS: stage9 mutations %d/%d behavior-killed"
          % (len(killed), len(MUTATIONS)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
