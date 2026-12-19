#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the ICC authority binding in the release provider core.

Each mutation is a small table of textual edits to yudi_icc_release_provider.c.
The host negative tests must fail for every mutant (a surviving mutant means a
fail-closed guard is untested). No device access, no MMIO and no RPMh send.

The boot-session byte comparison and the boot-session digest comparison are the
same check seen twice, so the mutant that removes it removes both copies and
declares the exact number of occurrences; a mismatch is reported as
NOT_APPLIED instead of silently mutating one copy.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-icc-authority-binding.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
PARENT = os.path.dirname(HERE)
FILES = [
    "yudi_icc_release_provider.c",
    "yudi_icc_release_provider.h",
    "yudi_icc_release_source.c",
    "yudi_icc_release_source.h",
    "yudi_icc_lease.c",
    "yudi_icc_lease.h",
    "yudi_rsc_runtime.h",
    "yudi_cmd_db.c",
    "yudi_cmd_db.h",
    "yudi_cx_power.h",
    "test_yudi_icc_release_provider.c",
]

MUTATIONS = [
    (
        "M01",
        "accept a replayed read sequence",
        (
            (
                "    if (!read_sequence || read_sequence <= authority->last_read_sequence)\n"
                "        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_REPLAY);\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M02",
        "skip the ledger generation comparison",
        (
            (
                "    if (input->software_ledger_generation !=\n"
                "        authority->software_ledger_generation)\n"
                "        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_GENERATION);\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M03",
        "skip both boot-session comparisons",
        (
            (
                "    if (!irp_bytes_equal(input->boot_session, authority->boot_session,\n"
                "                         YUDI_IRS_SESSION_BYTES))\n"
                "        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_SESSION);\n",
                "",
                1,
            ),
            (
                "    if (!irp_bytes_equal(session_digest, authority->session_digest,\n"
                "                         YUDI_IRP_SESSION_DIGEST_BYTES))\n"
                "        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_SESSION);\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M04",
        "skip the topology hash comparison",
        (
            (
                "    if (!irp_bytes_equal(topology_hash, authority->topology_hash,\n"
                "                         YUDI_IRS_HASH_BYTES) ||\n"
                "        !irp_bytes_equal(cmd_db_hash, authority->cmd_db_hash,\n"
                "                         YUDI_IRS_HASH_BYTES))\n",
                "    if (!irp_bytes_equal(cmd_db_hash, authority->cmd_db_hash,\n"
                "                         YUDI_IRS_HASH_BYTES))\n",
                1,
            ),
        ),
    ),
    (
        "M05",
        "skip the cmd-db hash comparison",
        (
            (
                "    if (!irp_bytes_equal(topology_hash, authority->topology_hash,\n"
                "                         YUDI_IRS_HASH_BYTES) ||\n"
                "        !irp_bytes_equal(cmd_db_hash, authority->cmd_db_hash,\n"
                "                         YUDI_IRS_HASH_BYTES))\n",
                "    if (!irp_bytes_equal(topology_hash, authority->topology_hash,\n"
                "                         YUDI_IRS_HASH_BYTES))\n",
                1,
            ),
        ),
    ),
    (
        "M06",
        "accept a partial cmd-db length",
        (
            (
                "    if (input->cmd_db_bytes_len != input->topology->cmd_db_size)\n"
                "        return YUDI_IRP_ERR_PARTIAL;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M07",
        "do not latch poison",
        (
            (
                "    if (!authority->poisoned) {\n"
                "        authority->poisoned = 1u;\n"
                "        authority->poison_reason = reason;\n"
                "    } else if (authority->poison_reason == 0) {\n"
                "        authority->poison_reason = reason;\n"
                "    }\n",
                "    authority->poison_reason = reason;\n",
                1,
            ),
        ),
    ),
    (
        "M08",
        "accept a zero arm sequence",
        (
            (
                "    if (!read_sequence)\n"
                "        return yudi_irp_authority_poison(authority, YUDI_IRP_ERR_REPLAY);\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M09",
        "allow re-arming an armed binding",
        (
            (
                "    if (authority->armed) return YUDI_IRP_ERR_UNBOUND;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M10",
        "observe an unarmed binding",
        (
            (
                "    if (!authority->armed) return YUDI_IRP_ERR_UNBOUND;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M11",
        "snapshot ignores its invalid-input reason",
        (
            (
                "    reason = provider_input_reason(&provider->input);\n"
                "    if (reason) return reason;\n",
                "    reason = provider_input_reason(&provider->input);\n"
                "    if (0) return reason;\n",
                1,
            ),
        ),
    ),
    (
        "M12",
        "arm stores no boot-session digest",
        (
            (
                "    if (yudi_irs_digest(input->boot_session, YUDI_IRS_SESSION_BYTES,\n"
                "                        session_digest) != YUDI_IRS_OK)\n"
                "        return YUDI_IRP_ERR_SESSION;\n",
                "    for (unsigned i = 0; i < YUDI_IRP_SESSION_DIGEST_BYTES; ++i)\n"
                "        session_digest[i] = 0;\n",
                1,
            ),
        ),
    ),
]


def run(cmd, cwd=None, timeout=180):
    return subprocess.run(
        cmd, cwd=cwd, timeout=timeout, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True
    )


def apply_edits(source, edits):
    """Apply every declared edit or none. Returns (mutated, problem)."""
    mutated = source
    for old, new, expected in edits:
        if expected < 1 or old == new:
            return None, "invalid edit declaration for %r" % old
        seen = mutated.count(old)
        if seen != expected:
            return None, "%d occurrence(s), expected %d, of %r" % (
                seen, expected, old)
        mutated = mutated.replace(old, new)
    return mutated, None


def main():
    compiler = os.environ.get("CC", "clang")
    # Zig/other wrappers may need a shell-split command line.
    compiler_cmd = compiler.split()
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-irp-mut-")
    try:
        for ident, description, edits in MUTATIONS:
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for name in FILES:
                source_dir = PARENT if name == "yudi_rsc_runtime.h" else HERE
                shutil.copy(os.path.join(source_dir, name),
                            os.path.join(work, name))
            source_path = os.path.join(work, "yudi_icc_release_provider.c")
            with open(source_path, "r", encoding="utf-8") as handle:
                source = handle.read()
            mutated, problem = apply_edits(source, edits)
            if problem:
                failures.append((ident, "NOT_APPLIED",
                                 "%s: %s" % (description, problem)))
                print("%s NOT_APPLIED: %s: %s" % (ident, description, problem))
                continue
            with open(source_path, "w", encoding="utf-8") as handle:
                handle.write(mutated)
            binary = os.path.join(work, "test")
            build = run(
                compiler_cmd + [
                    "-std=c11", "-O0", "-DYUDI_IRS_TRUSTED_PLATFORM",
                    "-I", work,
                    os.path.join(work, "test_yudi_icc_release_provider.c"),
                    source_path,
                    os.path.join(work, "yudi_icc_release_source.c"),
                    os.path.join(work, "yudi_icc_lease.c"),
                    os.path.join(work, "yudi_cmd_db.c"),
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
