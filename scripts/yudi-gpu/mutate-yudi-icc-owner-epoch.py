# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation checks for the ICC owner_epoch producer and gate consumer.

Each mutation is a single textual edit to yudi_icc_release_source.c or
yudi_gmu31_gate.c. The owner-epoch/gate host tests must fail for every mutant.
No device access.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-icc-owner-epoch.py
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = [
    "yudi_icc_release_source.c",
    "yudi_icc_release_source.h",
    "yudi_icc_release_source_test.h",
    "yudi_icc_lease.c",
    "yudi_icc_lease.h",
    "yudi_rsc_runtime.h",
    "test_yudi_icc_owner_epoch.c",
    "yudi_gmu31_gate.c",
    "yudi_gmu31_gate.h",
    "yudi_gmu31_gate_test.h",
    "yudi_gmu31_xnu.c",
    "yudi_gmu31_xnu.h",
    "yudi_gmu_evidence_source.c",
    "yudi_gmu_evidence_source.h",
    "yudi_gmu_log31.c",
    "yudi_gmu_log31.h",
    "yudi_gmu.h",
    "test_yudi_gmu31_gate.c",
]

# (id, target, test, description, old, new)
MUTATIONS = [
    (
        "OE01", "yudi_icc_release_source.c", "owner",
        "do not increment epoch on ownership change",
        "        ++slot->owner_epoch;\n",
        "",
    ),
    (
        "OE02", "yudi_icc_release_source.c", "owner",
        "advance epoch when ownership is unchanged",
        "    } else if (!irs_same(&slot->owner_tuple, &tuple, sizeof(tuple))) {\n",
        "    } else if (1) {\n",
    ),
    (
        "OE03", "yudi_icc_release_source.c", "owner",
        "wrap UINT64_MAX instead of failing closed",
        "        if (!slot->owner_epoch || slot->owner_epoch == UINT64_MAX)\n",
        "        if (!slot->owner_epoch)\n",
    ),
    (
        "OE04", "yudi_icc_release_source.c", "owner",
        "retained source still produces a new epoch",
        "    /* A retained source never produces a new ownership epoch. */\n"
        "    if (slot->retained) return YUDI_IRS_ERR_RETAINED;\n",
        "",
    ),
    (
        "OE05", "yudi_icc_release_source.c", "owner",
        "recompute ignores ownership tuple drift",
        "    if (!irs_same(&slot->owner_tuple, &tuple, sizeof(tuple)))\n"
        "        return YUDI_IRS_ERR_GENERATION;\n",
        "",
    ),
    (
        "OE06", "yudi_icc_release_source.c", "owner",
        "revalidate skips recomputed epoch compare",
        "        if (!binding->owner_epoch || binding->owner_epoch != owner_epoch)\n"
        "            return YUDI_IRS_ERR_GENERATION;\n",
        "",
    ),
    (
        "OE07", "yudi_icc_release_source.c", "owner",
        "binding does not persist produced epoch",
        "    b->owner_epoch = slot->owner_epoch;\n",
        "    b->owner_epoch = 0;\n",
    ),
    (
        "OE08", "yudi_icc_release_source.c", "owner",
        "execute skips producer call",
        "        rc = yudi_irs_owner_epoch_produce(source, lease_runtime, writers,\n"
        "                                          &owner_epoch);\n"
        "        if (rc != YUDI_IRS_OK) return rc;\n",
        "        rc = YUDI_IRS_OK;\n"
        "        owner_epoch = 1u;\n",
    ),
    (
        "OE09", "yudi_icc_release_source.c", "owner",
        "constructor accepts injected owner_epoch",
        "        !irs_zero_or_equal_u64(fields->owner_epoch,\n"
        "                               slot->binding.owner_epoch) ||\n",
        "",
    ),
    (
        "OE10", "yudi_icc_release_source.c", "owner",
        "ownership tuple omits software generation",
        "    out->software_generation = runtime->software_generation;\n",
        "",
    ),
    (
        "OE11", "yudi_icc_release_source.c", "owner",
        "ownership tuple omits lease id",
        "    out->lease_id = runtime->lease_id;\n",
        "",
    ),
    (
        "G01", "yudi_gmu31_gate.c", "gate",
        "gate bypasses owner_epoch producer check",
        "    if (!gate_owner_epoch_available(request)) {\n",
        "    if (0) {\n",
    ),
    (
        "G02", "yudi_gmu31_gate.c", "gate",
        "gate truncates 64-bit epoch instead of failing",
        "    if (epoch > 0xffffffffull) return 0;\n",
        "",
    ),
    (
        "G03", "yudi_gmu31_gate.c", "gate",
        "gate rejects legal TCS0 as zero sentinel",
        "        request->icc_binding->tcs >= YUDI_IL_TCS_COUNT)\n",
        "        !request->icc_binding->tcs ||\n"
        "        request->icc_binding->tcs >= YUDI_IL_TCS_COUNT)\n",
    ),
]


def run(cmd, cwd=None, timeout=180):
    return subprocess.run(
        cmd, cwd=cwd, timeout=timeout, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )


def build_cmd(compiler, work, test_kind, binary):
    if test_kind == "owner":
        return shlex.split(compiler) + [
            "-std=c11", "-O0", "-DYUDI_IRS_TRUSTED_PLATFORM",
            "-DYUDI_IRS_HOST_TEST_READINESS",
            "-DYUDI_IRS_HOST_TEST_SEAM", "-I", work,
            os.path.join(work, "test_yudi_icc_owner_epoch.c"),
            os.path.join(work, "yudi_icc_release_source.c"),
            os.path.join(work, "yudi_icc_lease.c"),
            "-o", binary,
        ]
    return shlex.split(compiler) + [
        "-std=c11", "-O0", "-DYUDI_IRS_TRUSTED_PLATFORM",
        "-DYUDI_IRS_HOST_TEST_READINESS",
        "-DYUDI_IRS_HOST_TEST_SEAM", "-I", work,
        os.path.join(work, "test_yudi_gmu31_gate.c"),
        os.path.join(work, "yudi_icc_release_source.c"),
        os.path.join(work, "yudi_icc_lease.c"),
        os.path.join(work, "yudi_gmu31_gate.c"),
        os.path.join(work, "yudi_gmu31_xnu.c"),
        os.path.join(work, "yudi_gmu_evidence_source.c"),
        os.path.join(work, "yudi_gmu_log31.c"),
        "-o", binary,
    ]


def main():
    compiler = os.environ.get("CC", "clang")
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-owner-mut-")
    try:
        for mutation in MUTATIONS:
            ident, target, test_kind, description, old, new = mutation
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for name in FILES:
                source_dir = (os.path.dirname(HERE)
                              if name == "yudi_rsc_runtime.h" else HERE)
                shutil.copy(os.path.join(source_dir, name),
                            os.path.join(work, name))
            source_path = os.path.join(work, target)
            with open(source_path, "r", encoding="utf-8") as handle:
                source = handle.read()
            if source.count(old) != 1:
                failures.append((ident, "NOT_APPLIED", description))
                print("%s NOT_APPLIED (%s): %s" %
                      (ident, target, description))
                continue
            with open(source_path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))
            binary = os.path.join(work, "test")
            build = run(build_cmd(compiler, work, test_kind, binary))
            if build.returncode != 0:
                print("%s killed (compile): %s" % (ident, description))
                continue
            outcome = run([binary], cwd=work)
            if outcome.returncode != 0:
                print("%s killed (test): %s" % (ident, description))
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
    sys.exit(main())
