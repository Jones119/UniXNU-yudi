#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the stage 8 SMMU/CP/ZAP offline contracts.

Each mutation is a single textual edit to one module. Every stage 8 host suite
is rebuilt for every mutant, so a guard cannot pass merely because its own test
file stopped linking. A survivor means the boundary has an untested guard.
No device access, no firmware file.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-stage8-contract.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCES = [
    "yudi_stage8_authority.c",
    "yudi_smmu_streams.c",
    "yudi_cp_microcode.c",
    "yudi_zap.c",
    "test_yudi_stage8_authority.c",
    "test_yudi_smmu_streams.c",
    "test_yudi_zap_fw.c",
    "test_yudi_cp_microcode.c",
] + sorted(name for name in os.listdir(HERE) if name.endswith(".h"))
AUTH = ["yudi_stage8_authority.c"]
SUITES = [
    ("authority", ["test_yudi_stage8_authority.c"] + AUTH),
    ("smmu", ["test_yudi_smmu_streams.c", "yudi_smmu_streams.c"] + AUTH),
    ("zap-fw", ["test_yudi_zap_fw.c", "yudi_zap.c"] + AUTH),
    ("cp-microcode", ["test_yudi_cp_microcode.c", "yudi_cp_microcode.c"] + AUTH),
]

MUTATIONS = [
    (
        "M01",
        "authorization: a second grant widens an armed gate",
        "yudi_stage8_authority.c",
        "    if (gate->granted) return YUDI_STAGE8_ERR_STATE;\n",
        "    if (0) return YUDI_STAGE8_ERR_STATE;\n",
    ),
    (
        "M02",
        "authorization: every domain query reports granted",
        "yudi_stage8_authority.c",
        "    if (!gate->armed || (gate->domains & domain_mask) != domain_mask)\n",
        "    if (0)\n",
    ),
    (
        "M03",
        "authorization: revoke leaves the gate re-armable",
        "yudi_stage8_authority.c",
        "    /* granted stays set: a revoked gate is terminal for this object, so"
        " even a\n"
        "     * never-armed gate cannot be authorized after an explicit"
        " revoke. */\n"
        "    gate->granted = 1u;\n",
        "    gate->granted = 0u;\n",
    ),
    (
        "M04",
        "authorization: init re-stamps a revoked gate",
        "yudi_stage8_authority.c",
        "    if (gate->magic == YUDI_STAGE8_GATE_MAGIC) return;\n",
        "    if (0) return;\n",
    ),
    (
        "M05",
        "SMMU: detach writes S2CR for a poisoned domain",
        "yudi_smmu_streams.c",
        "    if (domain->poisoned || domain->retained)"
        " return YUDI_SMMU_ERR_STATE;\n",
        "    if (0) return YUDI_SMMU_ERR_STATE;\n",
    ),
    (
        "M06",
        "SMMU: a failed table allocation is not poisoned",
        "yudi_smmu_streams.c",
        "        if (io->alloc_table(io->cookie, level, &phys)) {\n"
        "            smmu_poison(domain);\n",
        "        if (io->alloc_table(io->cookie, level, &phys)) {\n",
    ),
    (
        "M07",
        "SMMU: destroy ignores the issued generation",
        "yudi_smmu_streams.c",
        "    if (!smmu_live_ok(domain, &slot) || generation == 0u ||\n"
        "        generation != smmu_live[slot].generation)\n"
        "        return YUDI_SMMU_ERR_STATE;\n"
        "    if (domain->poisoned || domain->retained) {\n",
        "    (void)generation;\n"
        "    if (!smmu_live_ok(domain, &slot))\n"
        "        return YUDI_SMMU_ERR_STATE;\n"
        "    if (domain->poisoned || domain->retained) {\n",
    ),
    (
        "M08",
        "CP: upload accepts a payload verify() never saw",
        "yudi_cp_microcode.c",
        "    if (image->iova != mc->verified_iova ||\n"
        "        payload != mc->verified_payload ||\n"
        "        image->bytes_len <= image->header_bytes ||\n"
        "        (uint64_t)(image->bytes_len - image->header_bytes) != payload)\n"
        "        return YUDI_CP_ERR_VERIFY;\n",
        "    if (0) return YUDI_CP_ERR_VERIFY;\n",
    ),
    (
        "M09",
        "CP: upload skips the digest comparison",
        "yudi_cp_microcode.c",
        "        if (digest[i] != mc->digest[i])"
        " return YUDI_CP_ERR_VERIFY;\n",
        "        (void)digest[i];\n",
    ),
    (
        "M10",
        "CP: an idle-only read pointer passes as a fence",
        "yudi_cp_microcode.c",
        "    if (evidence->idle_only) return YUDI_CP_ERR_FENCE;\n",
        "    if (0) return YUDI_CP_ERR_FENCE;\n",
    ),
    (
        "M11",
        "CP: the fence ignores the scratch write",
        "yudi_cp_microcode.c",
        "    if (evidence->scratch_expected != queue->scratch_value ||\n"
        "        evidence->scratch_observed != evidence->scratch_expected)\n",
        "    if (0)\n",
    ),
    (
        "M12",
        "CP: a zero scratch value is accepted as proof",
        "yudi_cp_microcode.c",
        "    if (!queue->scratch_value) return YUDI_CP_ERR_INPUT;\n",
        "    if (0) return YUDI_CP_ERR_INPUT;\n",
    ),
    (
        "M13",
        "ZAP: load copies bytes verify() never hashed",
        "yudi_zap.c",
        "    if (ops->verify_digest(ops->cookie, segment, segment_len, "
        "fw->digest))\n        return YUDI_ZAP_FW_ERR_VERIFY;\n",
        "    if (0)\n        return YUDI_ZAP_FW_ERR_VERIFY;\n",
    ),
]


def run(argv, cwd=None):
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def main():
    raw = os.environ.get("CC")
    compiler = "clang" if raw is None else raw
    if not compiler or shutil.which(compiler) is None:
        # An unset CC means the documented default (clang); an explicitly empty
        # or missing compiler is NOT_RUN, never a traceback and never a pass.
        print("NOT_RUN: no C compiler (%r); stage8 mutations were not executed"
              % compiler, file=sys.stderr)
        return 77
    extra = os.environ.get("CFLAGS", "").split()
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-s3-mut-")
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
    print("stage8 mutation summary: %d/%d killed, %d survived, %d not applied"
          % (killed, total, len(survivors), len(failures)))
    return 0 if not survivors and not failures else 1


if __name__ == "__main__":
    sys.exit(main())
