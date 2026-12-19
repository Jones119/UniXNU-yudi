# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation checks for the offline RPMh/ICC adapter contract.

Each mutation is a single textual edit to yudi_rpmh_adapter.c. The adapter host
tests must fail for every mutant. No device access, no real MMIO.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-rpmh-adapter.py
"""
import os
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = [
    "yudi_rpmh_adapter.c",
    "yudi_rpmh_adapter.h",
    "yudi_rpmh_adapter_test.h",
    "yudi_rpmh_transport.c",
    "yudi_rpmh_transport.h",
    "yudi_cmd_db.c",
    "yudi_cmd_db.h",
    "yudi_icc.h",
    "yudi_cx_power.h",
    "test_yudi_rpmh_adapter.c",
]

MUTATIONS = [
    (
        "AD01",
        "accept missing/real MMIO backend",
        "    if (ops->backend != YUDI_RPMH_BACKEND_TEST_OPS &&\n"
        "        ops->backend != YUDI_RPMH_BACKEND_PLATFORM) {\n",
        "    if (0) {\n",
    ),
    (
        "AD02",
        "hardcode TCS slot identity to zero",
        "           (uint64_t)platform->tcs_id * platform->tcs_stride;\n",
        "           (uint64_t)0u * platform->tcs_stride;\n",
    ),
    (
        "AD03",
        "accept out-of-range TCS id",
        "    if (platform->tcs_id >= 32u) return YUDI_RPMH_ADAPTER_ERR_TCS;\n",
        "",
    ),
    (
        "AD04",
        "silently truncate out-of-range votes",
        "    if (vote_x > YUDI_ICC_BCM_VOTE_MASK || vote_y > YUDI_ICC_BCM_VOTE_MASK)\n"
        "        return YUDI_RPMH_ADAPTER_ERR_VOTE;\n",
        "",
    ),
    (
        "AD05",
        "accept malformed BCM aux length",
        "        if (entry.aux_bytes != 8u || !entry.aux)\n",
        "        if (!entry.aux)\n",
    ),
    (
        "AD06",
        "accept non-BCM command-db slave",
        "        if (entry.slave != YUDI_CMD_DB_BCM) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;\n",
        "",
    ),
    (
        "AD07",
        "ignore caller address delta",
        "        address64 = (uint64_t)entry.address + spec->address_delta;\n",
        "        address64 = entry.address;\n",
    ),
    (
        "AD08",
        "ignore wait_complete msgid selection",
        "        commands[i].msgid = spec->wait_complete\n"
        "                                ? YUDI_RSC_MSGID_WRITE_WAIT\n"
        "                                : YUDI_RPMH_ADAPTER_MSGID_WRITE;\n",
        "        commands[i].msgid = YUDI_RSC_MSGID_WRITE_WAIT;\n",
    ),
    (
        "AD09",
        "ignore caller-selected command slot",
        "        commands[i].slot = spec->slot;\n",
        "        commands[i].slot = 0u;\n",
    ),
    (
        "AD10",
        "drop duplicate BCM slot rejection",
        "        if (seen_slots & bit) {\n",
        "        if (0) {\n",
    ),
    (
        "AD11",
        "diagnose transport failure as not retained",
        "    result->retained = result->transport.retained != 0;\n",
        "    result->retained = 0u;\n",
    ),
    (
        "AD12",
        "drop partial-completion diagnosis",
        "        result->partial = 1u;\n",
        "",
    ),
    (
        "AD13",
        "treat unconfirmed completion as complete",
        "        result->outcome = YUDI_RPMH_OUTCOME_UNCONFIRMED;\n"
        "        result->stale_or_unconfirmed = 1u;\n",
        "        result->outcome = YUDI_RPMH_OUTCOME_COMPLETE;\n"
        "        result->complete = 1u;\n",
    ),
    (
        "AD14",
        "drop cleanup-failure diagnosis",
        "        result->cleanup_failed = 1u;\n",
        "",
    ),
    (
        "AD15",
        "allow nested execute during BUSY",
        "    if (adapter->transport.state == YUDI_RPMH_STATE_BUSY) {\n"
        "        result->adapter_rc = YUDI_RPMH_ADAPTER_ERR_REENTRY;\n"
        "        result->outcome = YUDI_RPMH_OUTCOME_REENTRY;\n"
        "        return result->adapter_rc;\n"
        "    }\n",
        "",
    ),
    (
        "AD16",
        "invoke transport after retained instead of refusing",
        "    if (adapter->retained ||\n"
        "        adapter->transport.state == YUDI_RPMH_STATE_RETAINED) {\n",
        "    if (0) {\n",
    ),
    (
        "AD17",
        "re-initialize retained adapter",
        "    if (adapter->magic == YUDI_RPMH_ADAPTER_MAGIC &&\n"
        "        (adapter->retained ||\n"
        "         adapter->transport.state == YUDI_RPMH_STATE_RETAINED))\n"
        "        return YUDI_RPMH_ADAPTER_ERR_RETAINED;\n",
        "",
    ),
    (
        "AD18",
        "accept mismatched ops struct_version/struct_size",
        "    if (ops->struct_version != YUDI_RPMH_ADAPTER_VERSION ||\n"
        "        ops->struct_size != (uint32_t)sizeof(*ops)) {\n",
        "    if (0) {\n",
    ),
    (
        "AD19",
        "accept malformed zero command-db width_raw as width 1",
        "        if (!width_raw) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;\n",
        "        if (0) return YUDI_RPMH_ADAPTER_ERR_CMD_DB;\n",
    ),
]


def run(cmd, cwd=None, timeout=180):
    return subprocess.run(
        cmd, cwd=cwd, timeout=timeout, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )


def main():
    compiler = os.environ.get("CC", "clang")
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-adapter-mut-")
    try:
        for mutation in MUTATIONS:
            ident, description, old, new = mutation
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for name in FILES:
                shutil.copy(os.path.join(HERE, name),
                            os.path.join(work, name))
            source_path = os.path.join(work, "yudi_rpmh_adapter.c")
            with open(source_path, "r", encoding="utf-8") as handle:
                source = handle.read()
            if source.count(old) != 1:
                failures.append((ident, "NOT_APPLIED", description))
                print("%s NOT_APPLIED: %s" % (ident, description))
                continue
            with open(source_path, "w", encoding="utf-8") as handle:
                handle.write(source.replace(old, new, 1))
            binary = os.path.join(work, "test")
            build = run(shlex.split(compiler) + [
                "-std=c11", "-O0", "-DYUDI_RPMH_ADAPTER_HOST_TEST",
                "-I", work,
                os.path.join(work, "test_yudi_rpmh_adapter.c"),
                source_path,
                os.path.join(work, "yudi_cmd_db.c"),
                os.path.join(work, "yudi_rpmh_transport.c"),
                "-o", binary,
            ])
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
