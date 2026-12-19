# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation checks for the gated ICC -> RPMh commit backend.

Each mutation is a single textual edit to yudi_icc_commit_rpmh.c. The backend
host tests must fail for every mutant. No device access, no real MMIO, no DDR.

CR07 ("accept an OK transport without the ACK/idle/cleanup evidence") is not
listed: yudi_rpmh_transport.c only returns YUDI_RPMH_OK after every enabled
command reports ISSUED|COMPL, the TCS is idle and cleanup succeeded, so no host
input can produce an OK result with incomplete masks. The check stays as
defense in depth against a different transport implementation and is therefore
an equivalent (unkillable) mutant today.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-icc-commit-rpmh.py
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = [
    "yudi_icc_commit_rpmh.c",
    "yudi_icc_commit_rpmh.h",
    "test_yudi_icc_commit_rpmh.c",
    "yudi_icc_commit.c",
    "yudi_icc_commit.h",
    "yudi_icc_txn.c",
    "yudi_icc_txn.h",
    "yudi_provider_ledger.c",
    "yudi_provider_ledger.h",
    "yudi_voter_model.c",
    "yudi_voter_model.h",
    "yudi_rpmh_transport.c",
    "yudi_rpmh_transport.h",
    "yudi_rpmh_adapter.h",
    "yudi_cx_power.h",
]

MUTATIONS = [
    (
        "CR01",
        "allow the unarmed backend to reach the register path",
        "    if (!backend->armed) {\n"
        "        /* Read-only default: refuse before validating or touching a register. */\n"
        "        ++backend->refused;\n"
        "        backend->last_error = YUDI_ICCR_ERR_AUTH;\n"
        "        return YUDI_ICC_XFER_REJECTED;\n"
        "    }\n",
        "",
    ),
    (
        "CR02",
        "accept a missing or forged authorization token",
        "    if (!auth->write_enable || auth->token != YUDI_ICCR_AUTH_TOKEN)\n"
        "        return YUDI_ICCR_ERR_AUTH;\n",
        "",
    ),
    (
        "CR03",
        "ignore the sticky poison on send",
        "    if (backend->poisoned) {\n"
        "        ++backend->refused;\n"
        "        backend->last_error = YUDI_ICCR_ERR_POISONED;\n"
        "        return YUDI_ICC_XFER_REJECTED;\n"
        "    }\n",
        "",
    ),
    (
        "CR04",
        "re-initialize a poisoned backend",
        "        if (backend->poisoned) return YUDI_ICCR_ERR_POISONED;\n",
        "",
    ),
    (
        "CR05",
        "report a pre-write refusal as already written",
        "    if (!backend->last_result.retained) {\n",
        "    if (0) {\n",
    ),
    (
        "CR06",
        "drop duplicate-submission detection",
        "    if (iccr_seen(backend, observed_generation, digest)) {\n",
        "    if (0) {\n",
    ),
    (
        "CR08",
        "accept a non-apps voter command",
        "        if (command->voter_index != 0u) return YUDI_ICCR_ERR_SEGMENT;\n",
        "",
    ),
    (
        "CR09",
        "ignore the wait flag when selecting the msgid",
        "        rpmh->msgid = command->wait ? YUDI_RSC_MSGID_WRITE_WAIT\n"
        "                                    : YUDI_RPMH_ADAPTER_MSGID_WRITE;\n",
        "        rpmh->msgid = YUDI_RPMH_ADAPTER_MSGID_WRITE;\n",
    ),
    (
        "CR10",
        "hide a cleanup failure from the commit core",
        "        *cleanup_rc = rc;\n",
        "        *cleanup_rc = 0;\n",
    ),
    (
        "CR11",
        "report a bounded timeout as success",
        "    case YUDI_RPMH_ERR_TIMEOUT:\n"
        "        yudi_iccr_poison(backend, rc);\n"
        "        return YUDI_ICC_XFER_TIMEOUT;\n",
        "    case YUDI_RPMH_ERR_TIMEOUT:\n"
        "        yudi_iccr_poison(backend, rc);\n"
        "        return YUDI_ICC_XFER_OK;\n",
    ),
    (
        "CR12",
        "treat a partial completion as complete",
        "        ++backend->partial_completions;\n"
        "        yudi_iccr_poison(backend, rc);\n"
        "        return YUDI_ICC_XFER_TIMEOUT;\n",
        "        ++backend->partial_completions;\n"
        "        *complete = 1u;\n"
        "        return YUDI_ICC_XFER_OK;\n",
    ),
    (
        "CR13",
        "forget a successful submission so it can be replayed",
        "        iccr_track(backend, observed_generation, digest);\n",
        "",
    ),
    (
        "CR14",
        "allow a zero completion timeout",
        "    if (tcs != backend->tcs_id || !timeout_us) {\n",
        "    if (tcs != backend->tcs_id) {\n",
    ),
    (
        "CR15",
        "accept a platform bundle with missing register ops",
        "    return iccr_ops_valid(platform->ops);\n",
        "    return 1;\n",
    ),
    (
        "CR16",
        "ignore the caller's command address",
        "        rpmh->address = command->address;\n",
        "        rpmh->address = 0u;\n",
    ),
    (
        "CR17",
        "reuse a DONE transport without rearming it (M1)",
        "    if (backend->transport.state != YUDI_RPMH_STATE_DONE)\n"
        "        return YUDI_ICCR_ERR_STATE;\n"
        "    if (yudi_rpmh_transport_init(&backend->transport) != YUDI_RPMH_OK)\n"
        "        return YUDI_ICCR_ERR_STATE;\n",
        "    if (backend->transport.state != YUDI_RPMH_STATE_DONE)\n"
        "        return YUDI_ICCR_ERR_STATE;\n",
    ),
    (
        "CR18",
        "accept segment masks that disagree with the command flags",
        "    if (commit_mask != segment->commit_mask || wait_mask != segment->wait_mask)\n"
        "        return YUDI_ICCR_ERR_SEGMENT;\n",
        "",
    ),
]


def run(cmd, cwd=None, timeout=180):
    return subprocess.run(
        cmd, cwd=cwd, timeout=timeout, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )


def build_command(compiler, work, source_path, binary):
    return shlex.split(compiler) + [
        "-std=c11", "-O0", "-UNDEBUG", "-I", work,
        os.path.join(work, "test_yudi_icc_commit_rpmh.c"),
        source_path,
        os.path.join(work, "yudi_icc_commit.c"),
        os.path.join(work, "yudi_icc_txn.c"),
        os.path.join(work, "yudi_provider_ledger.c"),
        os.path.join(work, "yudi_voter_model.c"),
        os.path.join(work, "yudi_rpmh_transport.c"),
        "-o", binary,
    ]


def main():
    compiler = os.environ.get("CC", "clang")
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-icc-commit-rpmh-mut-")
    try:
        for mutation in MUTATIONS:
            ident, description, old, new = mutation
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for name in FILES:
                shutil.copy(os.path.join(HERE, name),
                            os.path.join(work, name))
            source_path = os.path.join(work, "yudi_icc_commit_rpmh.c")
            with open(source_path, "r", encoding="utf-8") as handle:
                source = handle.read()
            if source.count(old) != 1:
                failures.append((ident, "NOT_APPLIED", description))
                print("%s NOT_APPLIED: %s" % (ident, description))
                continue
            with open(source_path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))
            binary = os.path.join(work, "test")
            build = run(build_command(compiler, work, source_path, binary))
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
