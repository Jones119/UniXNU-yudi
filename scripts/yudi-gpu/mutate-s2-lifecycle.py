#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the S2 BO/ring/adapter/CP lifecycle bounds.

Each mutation is a single textual edit to one module.  The host negative tests
must fail for every mutant; a survivor means the boundary has an untested
guard.  Every suite is built for every mutant so a guard cannot pass merely
because its own test file stopped linking.  No device access.

Usage:
    CC=clang scripts/yudi-gpu/run-s2-mutations.sh
    CC=clang scripts/yudi-gpu/mutate-s2-lifecycle.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCES = [
    "yudi_gpu_bo.c",
    "yudi_gpu_bo.h",
    "yudi_gpu_ring.c",
    "yudi_gpu_ring.h",
    "yudi_gpu_adapter.c",
    "yudi_gpu_adapter.h",
    "yudi_a730_cp.c",
    "yudi_a730_cp.h",
    "yudi_fence.c",
    "yudi_fence.h",
    "test_yudi_gpu_bo.c",
    "test_yudi_fence.c",
    "test_yudi_gpu_ring.c",
    "test_yudi_gpu_adapter.c",
    "test_yudi_a730_cp.c",
    "test_yudi_gpu_fake.h",
]
COMMON = ["yudi_fence.c", "yudi_gpu_bo.c"]
SUITES = [
    ("bo", ["test_yudi_gpu_bo.c", "yudi_gpu_bo.c"]),
    ("fence", ["test_yudi_fence.c"] + COMMON),
    ("ring", ["test_yudi_gpu_ring.c", "yudi_gpu_ring.c"] + COMMON),
    ("a730-cp",
     ["test_yudi_a730_cp.c", "yudi_a730_cp.c", "yudi_gpu_ring.c"] + COMMON),
    ("adapter",
     ["test_yudi_gpu_adapter.c", "yudi_gpu_adapter.c", "yudi_gpu_ring.c"] +
     COMMON),
]

MUTATIONS = [
    (
        "M01",
        "B1: free ignores the lease generation",
        "yudi_gpu_adapter.c",
        "    if (adapter->owned[index].lease_tag != bo->lease_tag) {\n",
        "    if (0) {\n",
    ),
    (
        "M02",
        "B2: public map ignores the owner claim",
        "yudi_gpu_bo.c",
        "    if (bo->map_owner != YUDI_GPU_BO_OWNER_NONE) {\n",
        "    if (0) {\n",
    ),
    (
        "M03",
        "B3: ring idle clears latches without a proof",
        "yudi_gpu_ring.c",
        "    if (ring->consumption_proof == YUDI_GPU_RING_PROOF_NONE) {\n",
        "    if (0) {\n",
    ),
    (
        "M04",
        "B3: adapter idle drops the bound-evidence half",
        "yudi_gpu_adapter.c",
        "            ring->consumption_proof != "
        "YUDI_GPU_RING_PROOF_DEVICE_INVALIDATE)\n",
        "            0)\n",
    ),
    (
        "M05",
        "B3: adapter idle accepts a ring it never adopted",
        "yudi_gpu_adapter.c",
        "    if (!adapter->ring || adapter->ring != ring ||\n"
        "        adapter->ring_generation != ring->generation)\n"
        "        return YUDI_GPU_ADAPTER_STATE;\n",
        "    if (0)\n        return YUDI_GPU_ADAPTER_STATE;\n",
    ),
    (
        "M06",
        "B4: CP start zeroes the object before validating",
        "yudi_a730_cp.c",
        "    /* Validate every input before the object or a register is touched."
        "  A\n",
        "    if (!cp) return YUDI_A730_CP_INVALID;\n"
        "    zero_bytes(cp, sizeof(*cp));\n"
        "    /* Validate every input before the object or a register is touched."
        "  A\n",
    ),
    (
        "M07",
        "B5: ring stops checking that its backing BOs are live",
        "yudi_gpu_ring.c",
        "    return bo && bo->allocated && bo->mapped && !bo->poisoned;\n",
        "    return bo != 0;\n",
    ),
    (
        "M08",
        "B5: the plain setter clears dma_active again",
        "yudi_gpu_bo.c",
        "    if (!active) return YUDI_GPU_BO_STATE;\n",
        "    if (!active) { bo->dma_active = 0; return YUDI_GPU_BO_OK; }\n",
    ),
    (
        "M09",
        "M1: ring init adopts a wiped live address",
        "yudi_gpu_ring.c",
        "    if (ring_slot_find(ring) >= 0) return YUDI_GPU_RING_STATE;\n",
        "    if (0) return YUDI_GPU_RING_STATE;\n",
    ),
    (
        "M10",
        "M1: adapter init adopts a wiped live address",
        "yudi_gpu_adapter.c",
        "    if (adapter_slot_find(adapter) >= 0) "
        "return YUDI_GPU_ADAPTER_STATE;\n",
        "    if (0) return YUDI_GPU_ADAPTER_STATE;\n",
    ),
    (
        "M11",
        "M-1: CP init adopts a wiped live address",
        "yudi_a730_cp.c",
        "    slot = cp_slot_find(cp);\n    if (slot >= 0) {\n",
        "    slot = -1;\n    if (slot >= 0) {\n",
    ),
    (
        "M12",
        "minor2: ring rebinding replaces the adopted ring",
        "yudi_gpu_adapter.c",
        "    if (adapter->ring) {\n",
        "    if (0) {\n",
    ),
    (
        "M13",
        "minor1: audit attributes map refusals across backends",
        "yudi_gpu_adapter.c",
        "        if (bo->allocated && bo->ops == adapter->mem) {\n"
        "            /* The refusal counter lives on the object, not on the "
        "backend it\n",
        "        out->public_map_refusals += bo->map_refused;\n"
        "        if (bo->allocated && bo->ops == adapter->mem) {\n"
        "            /* The refusal counter lives on the object, not on the "
        "backend it\n",
    ),
    (
        "M14",
        "minor2: bind_ring adopts an unprogrammed or retired ring",
        "yudi_gpu_adapter.c",
        "    if (!yudi_gpu_ring_live(ring) || !ring->programmed)\n"
        "        return YUDI_GPU_ADAPTER_STATE;\n",
        "    if (0)\n        return YUDI_GPU_ADAPTER_STATE;\n",
    ),
    (
        "M15",
        "CP capacity: slot_free always returns slot 0",
        "yudi_a730_cp.c",
        "    for (unsigned i = 0; i < YUDI_A730_CP_MAX_LIVE; ++i)\n"
        "        if (!cp_live[i].cp) return (int)i;\n"
        "    return -1;\n",
        "    for (unsigned i = 0; i < YUDI_A730_CP_MAX_LIVE; ++i)\n"
        "        if (!cp_live[i].cp) return 0;\n"
        "    return -1;\n",
    ),
    (
        "M16",
        "CP capacity: live table grows past 32 slots",
        "yudi_a730_cp.c",
        "#define YUDI_A730_CP_MAX_LIVE 32u\n",
        "#define YUDI_A730_CP_MAX_LIVE 64u\n",
    ),
    (
        "M17",
        "CP capacity: reset does not release the live slot",
        "yudi_a730_cp.c",
        "    zero_bytes(cp, sizeof(*cp));\n"
        "    cp_live[slot].cp = 0;\n"
        "    cp_live[slot].generation = 0;\n"
        "    return YUDI_A730_CP_OK;\n",
        "    zero_bytes(cp, sizeof(*cp));\n"
        "    return YUDI_A730_CP_OK;\n",
    ),
]


def run(argv, cwd=None):
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def main():
    compiler = os.environ.get("CC", "clang")
    extra = os.environ.get("CFLAGS", "").split()
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-s2-mut-")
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
                print("%s NOT_APPLIED: %s" % (ident, description))
                continue
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))

            killed_by = None
            for suite, files in SUITES:
                binary = os.path.join(work, "test_" + suite)
                build = run([compiler, "-std=c11", "-O1", "-Wall", "-Wextra",
                             "-Werror", "-I", work] +
                            [os.path.join(work, f) for f in files] +
                            extra + ["-o", binary])
                if build.returncode != 0:
                    killed_by = suite + " (compile)"
                    break
                if run([binary], cwd=work).returncode != 0:
                    killed_by = suite + " (test)"
                    break
            if killed_by:
                print("%s killed by %s: %s" % (ident, killed_by, description))
            else:
                print("%s SURVIVED: %s" % (ident, description))
                survivors.append((ident, description))
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)

    for ident, description, status in failures:
        print("%s %s: %s" % (ident, status, description), file=sys.stderr)
    total = len(MUTATIONS)
    killed = total - len(survivors) - len(failures)
    print("mutation summary: %d/%d killed, %d survived, %d not applied"
          % (killed, total, len(survivors), len(failures)))
    return 0 if not survivors and not failures else 1


if __name__ == "__main__":
    sys.exit(main())
