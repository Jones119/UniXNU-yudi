#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation proof for the stage 10 offline error-injection matrices.

Each mutation is one textual edit to one production module. The stage10 matrix
that targets that module is rebuilt from the mutated source; if the matrix
still exits 0 the guard it claims to cover is untested and the mutation is
reported as SURVIVED. No device access, no firmware file.

Usage:
    CC=clang scripts/yudi-gpu/mutate-stage10-matrix.py
    CC="python3 -m ziglang cc" scripts/yudi-gpu/mutate-stage10-matrix.py
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))

SUITES = {
    "rpmh": [
        "test_yudi_stage10_rpmh_matrix.c",
        "yudi_rpmh_transport.c",
    ],
    "icc": [
        "test_yudi_stage10_icc_matrix.c",
        "yudi_icc_commit.c",
        "yudi_icc_txn.c",
        "yudi_provider_ledger.c",
        "yudi_voter_model.c",
        "yudi_icc_commit_rpmh.c",
        "yudi_rpmh_transport.c",
    ],
    "authority": [
        "test_yudi_stage10_icc_authority_matrix.c",
        "yudi_icc_release_provider.c",
        "yudi_icc_release_source.c",
        "yudi_icc_lease.c",
        "yudi_cmd_db.c",
    ],
    "smmu-cp": [
        "test_yudi_stage10_smmu_cp_matrix.c",
        "yudi_smmu_streams.c",
        "yudi_stage8_authority.c",
        "yudi_cp_microcode.c",
        "yudi_zap.c",
    ],
    "stage9": [
        "test_yudi_stage10_stage9_matrix.c",
        "yudi_iogpu_abi.c",
        "yudi_gop_present.c",
        "yudi_turnip_abi.c",
        "yudi_stage9_authority.c",
    ],
    "hfi": [
        "test_yudi_stage10_hfi_prep_matrix.c",
        "yudi_gmu31_hfi_prep.c",
        "yudi_hfi.c",
        "yudi_hfi_contract.c",
        "yudi_gmu_platform.c",
    ],
}

MUTATIONS = [
    (
        "M01",
        "RPMh: a started transaction is not retained",
        "rpmh",
        "yudi_rpmh_transport.c",
        "    if (started) {\n",
        "    if (started && 0) {\n",
    ),
    (
        "M02",
        "ICC commit: a partial payload is not flagged hardware-retained",
        "icc",
        "yudi_icc_commit.c",
        "    out->hardware_retained = commit_payload_started(out) &&\n"
        "                             out->succeeded_segments < out->segment_count;\n",
        "    out->hardware_retained = 0;\n",
    ),
    (
        "M03",
        "ICC authority: a ledger generation change is accepted",
        "authority",
        "yudi_icc_release_provider.c",
        "    if (input->software_ledger_generation !=\n"
        "        authority->software_ledger_generation)\n",
        "    if (0)\n",
    ),
    (
        "M04",
        "SMMU: a poisoned domain detaches and writes S2CR",
        "smmu-cp",
        "yudi_smmu_streams.c",
        "    if (domain->poisoned || domain->retained) return YUDI_SMMU_ERR_STATE;\n",
        "    if (0) return YUDI_SMMU_ERR_STATE;\n",
    ),
    (
        "M05",
        "CP: upload skips the verified digest comparison",
        "smmu-cp",
        "yudi_cp_microcode.c",
        "        if (digest[i] != mc->digest[i]) return YUDI_CP_ERR_VERIFY;\n",
        "        (void)digest[i];\n",
    ),
    (
        "M06",
        "IOGPU: a zero or mismatched fence is accepted",
        "stage9",
        "yudi_iogpu_abi.c",
        "    if (fence == 0u || fence != submission->fence_target) {\n",
        "    if (0) {\n",
    ),
    (
        "M07",
        "GOP: a non-zero completion status flips the frame",
        "stage9",
        "yudi_gop_present.c",
        "    if (status != 0u) {\n",
        "    if (0) {\n",
    ),
    (
        "M08",
        "HFI prep: a stage31 request is prepared as stage32",
        "hfi",
        "yudi_gmu31_hfi_prep.c",
        "    if (input->stage != YUDI_HFI_CONTRACT_STAGE32)\n",
        "    if (0)\n",
    ),
]


def run(argv, cwd=None):
    return subprocess.run(argv, cwd=cwd, capture_output=True, text=True)


def read(path):
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def main():
    raw = os.environ.get("CC")
    compiler = shlex.split(raw if raw is not None else "clang")
    if not compiler or shutil.which(compiler[0]) is None:
        print("NOT_RUN: no C compiler (%r); stage10 mutations were not executed"
              % (raw if raw is not None else "clang"), file=sys.stderr)
        return 77
    extra = os.environ.get("CFLAGS", "").split()
    survivors = []
    not_applied = []
    temp_root = tempfile.mkdtemp(prefix="yudi-s10-mut-")
    try:
        for ident, description, suite, name, old, new in MUTATIONS:
            work = os.path.join(temp_root, ident, "yudi-gpu")
            os.makedirs(work)
            for entry in sorted(os.listdir(HERE)):
                if entry.endswith(".c") or entry.endswith(".h"):
                    shutil.copy(os.path.join(HERE, entry),
                                os.path.join(work, entry))
            for entry in sorted(os.listdir(os.path.join(ROOT, "scripts"))):
                if entry.endswith(".h"):
                    shutil.copy(os.path.join(ROOT, "scripts", entry),
                                os.path.join(temp_root, ident, entry))
            path = os.path.join(work, name)
            source = read(path)
            if source.count(old) != 1:
                not_applied.append((ident, description))
                print("%s NOT_APPLIED: %s" % (ident, description))
                continue
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))

            binary = os.path.join(work, "stage10-" + suite)
            files = [os.path.join(work, f) for f in SUITES[suite]]
            build = run(compiler + ["-std=c11", "-O1", "-Wall", "-Wextra",
                                    "-Werror", "-I", work, "-I",
                                    os.path.dirname(work)] + files + extra +
                       ["-o", binary])
            if build.returncode != 0:
                survivors.append((ident, description, "compile failed"))
                print("%s SURVIVED (compile failed): %s" % (ident, description))
                continue
            execute = run([binary], cwd=work)
            if execute.returncode != 0:
                print("%s killed by %s matrix: %s" % (ident, suite,
                                                      description))
            else:
                survivors.append((ident, description, "matrix stayed green"))
                print("%s SURVIVED: %s" % (ident, description))
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)

    for ident, description in not_applied:
        print("%s NOT_APPLIED: %s" % (ident, description), file=sys.stderr)
    total = len(MUTATIONS)
    killed = total - len(survivors) - len(not_applied)
    print("stage10 mutation summary: %d/%d killed, %d survived, %d not applied"
          % (killed, total, len(survivors), len(not_applied)))
    return 0 if not survivors and not not_applied else 1


if __name__ == "__main__":
    sys.exit(main())
