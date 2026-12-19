#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Mutation check for the ICC/transport release-source contract.

Each mutation is a small table of textual edits to yudi_icc_release_source.c.
The host negative tests must fail for every mutant (a surviving mutant means
the contract has an untested guard). No device access.

Some guards are duplicated on purpose (defense in depth): lease_current() and
irs_owner_tuple_build() both validate the lease, and revalidate() re-checks the
binding against the live runtime. Removing a single copy therefore leaves the
contract enforced and produces an equivalent mutant that no test can kill, so a
mutation removes the guard at every site. Every edit declares the exact number
of occurrences it expects; a mismatch is reported as NOT_APPLIED instead of
silently mutating one copy.

Usage:
    CC=clang scripts/yudi-gpu/mutate-yudi-icc-release-source.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FILES = [
    "yudi_icc_release_source.c",
    "yudi_icc_release_source.h",
    "yudi_icc_lease.c",
    "yudi_icc_lease.h",
    "yudi_rsc_runtime.h",
    "test_yudi_icc_release_source.c",
]

MUTATIONS = [
    (
        "M01",
        "accept any TCS value",
        (
            (
                "    if (plan->tcs >= YUDI_IL_TCS_COUNT) return 0;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M02",
        "accept non-apps DRV",
        (
            (
                "    if (plan->drv != YUDI_RSC_DRV_APPS) return 0;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M03",
        "drop topology revision check",
        (
            (
                "    if (!plan->topology_revision || !plan->cmd_db_revision ||\n",
                "    if (!plan->cmd_db_revision ||\n",
                1,
            ),
        ),
    ),
    (
        "M04",
        "drop cmd-db revision check",
        (
            (
                "    if (!plan->topology_revision || !plan->cmd_db_revision ||\n"
                "        !plan->software_ledger_generation)\n",
                "    if (!plan->topology_revision ||\n"
                "        !plan->software_ledger_generation)\n",
                1,
            ),
        ),
    ),
    (
        "M05",
        "drop ledger generation check",
        (
            (
                "    if (!plan->topology_revision || !plan->cmd_db_revision ||\n"
                "        !plan->software_ledger_generation)\n",
                "    if (!plan->topology_revision || !plan->cmd_db_revision)\n",
                1,
            ),
        ),
    ),
    (
        "M06",
        "accept zero commands",
        (
            (
                "    if (plan->command_count == 0 ||\n",
                "    if (\n",
                1,
            ),
        ),
    ),
    (
        "M07",
        "drop topology pointer check",
        (
            (
                "    if (!plan->topology_snapshot || !plan->topology_bytes ||\n",
                "    if (!plan->topology_bytes ||\n",
                1,
            ),
        ),
    ),
    (
        "M08",
        "accept all-zero topology",
        (
            (
                "    if (!irs_any_nonzero(plan->topology_snapshot, plan->topology_bytes) ||\n"
                "        !irs_any_nonzero(plan->cmd_db_snapshot, plan->cmd_db_bytes))\n"
                "        return 0;\n",
                "    if (!irs_any_nonzero(plan->cmd_db_snapshot, plan->cmd_db_bytes))\n"
                "        return 0;\n",
                1,
            ),
        ),
    ),
    (
        "M09",
        "drop command TCS match",
        (
            (
                "        if (cmd->tcs != plan->tcs || cmd->slot != 0) return 0;\n",
                "        if (cmd->slot != 0) return 0;\n",
                1,
            ),
        ),
    ),
    (
        "M10",
        "accept all-zero command",
        (
            (
                "        if (!(cmd->msgid | cmd->address | cmd->data)) return 0;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M11",
        "accept stale read sequence",
        (
            (
                "    if (slot->read_seen && sequence <= slot->last_read_sequence)\n"
                "        return YUDI_IRS_ERR_SEQUENCE;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M12",
        "drop ledger/observed equality",
        (
            (
                "    if (!ledger_generation || ledger_generation != observed_generation ||\n",
                "    if (!ledger_generation ||\n",
                1,
            ),
        ),
    ),
    (
        "M13",
        "drop writer registered check",
        (
            (
                "        if (!writers->writers[i].registered || !writers->writers[i].same_lock)\n",
                "        if (!writers->writers[i].same_lock)\n",
                1,
            ),
        ),
    ),
    (
        "M14",
        "drop writer DRV match",
        (
            (
                "        if (writers->writers[i].drv != slot->drv) return 0;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M15",
        "accept unregistered known writers",
        (
            (
                "    if (writers->init_state != YUDI_RSC_RUNTIME_READY ||\n"
                "        writers->unregistered_known_writers != 0)\n"
                "        return 0;\n",
                "    if (writers->init_state != YUDI_RSC_RUNTIME_READY)\n"
                "        return 0;\n",
                1,
            ),
        ),
    ),
    (
        "M16",
        "accept non-HELD lease in lease_current and owner tuple",
        (
            (
                "    if (runtime->state != YUDI_IL_LEASE_HELD) return 0;\n",
                "",
                1,
            ),
            (
                "    if (runtime->state != YUDI_IL_LEASE_HELD) return YUDI_IRS_ERR_RUNTIME;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M17",
        "drop runtime TCS match in lease_current and owner tuple",
        (
            (
                "    if (runtime->drv != slot->drv || runtime->tcs != slot->tcs) return 0;\n",
                "    if (runtime->drv != slot->drv) return 0;\n",
                1,
            ),
            (
                "    if (runtime->drv != slot->drv || runtime->tcs != slot->tcs)\n"
                "        return YUDI_IRS_ERR_RUNTIME;\n",
                "    if (runtime->drv != slot->drv)\n"
                "        return YUDI_IRS_ERR_RUNTIME;\n",
                1,
            ),
        ),
    ),
    (
        "M18",
        "drop transaction binding in lease_current and owner tuple",
        (
            (
                "        runtime->transaction_hash != transaction)\n",
                "        0)\n",
                2,
            ),
        ),
    ),
    (
        "M19",
        "drop lease expiry check",
        (
            (
                "    if (!now || !runtime->expires_at || runtime->expires_at == UINT64_MAX ||\n"
                "        now >= runtime->expires_at)\n"
                "        return 0;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M20",
        "do not retain slot state",
        (
            (
                "        slot->retained = 1;\n",
                "        slot->retained = 0;\n",
                1,
            ),
        ),
    ),
    (
        "M21",
        "do not quarantine retained TCS",
        (
            (
                "        irs_block_tcs(slot->drv, slot->tcs);\n"
                "        (void)yudi_il_runtime_quarantine_tcs(lease_runtime, slot->tcs);\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M22",
        "trust public binding authorization",
        (
            (
                "    if (!slot->release_authorized) return 0;\n"
                "    if (yudi_irs_binding_validate(source, binding) != YUDI_IRS_OK) return 0;\n",
                "    if (binding->authenticated == 1) return 1;\n",
                1,
            ),
        ),
    ),
    (
        "M23",
        "skip private binding comparison and seal",
        (
            (
                "    if (!irs_same(binding, &slot->binding, sizeof(*binding))) {\n"
                "        ++slot->rejected_seals;\n"
                "        return YUDI_IRS_ERR_SEAL;\n"
                "    }\n"
                "    if (!binding->binding_seal ||\n"
                "        binding->binding_seal != irs_binding_seal(slot, binding))\n"
                "        return YUDI_IRS_ERR_SEAL;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M24",
        "accept non-apps domain",
        (
            (
                "    if (plan->domain != YUDI_IRS_DOMAIN_APPS) return 0;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M25",
        "accept zero lease owner in lease_current and owner tuple",
        (
            (
                "    if (!runtime->lease_id || !runtime->owner_id) return 0;\n",
                "    if (!runtime->lease_id) return 0;\n",
                1,
            ),
            (
                "    if (!runtime->lease_id || !runtime->owner_id ||\n"
                "        !runtime->software_generation)\n",
                "    if (!runtime->lease_id ||\n"
                "        !runtime->software_generation)\n",
                1,
            ),
        ),
    ),
    (
        "M26",
        "skip expected private comparison and seal",
        (
            (
                "    if (!slot->expected_emitted ||\n"
                "        !irs_same(expected, &slot->expected, sizeof(*expected)))\n"
                "        return YUDI_IRS_ERR_SEAL;\n"
                "    if (!expected->authority_seal ||\n"
                "        expected->authority_seal != irs_expected_seal(slot, expected))\n"
                "        return YUDI_IRS_ERR_SEAL;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M27",
        "accept wrong handle cookie",
        (
            (
                "    if (!slot->used || slot->cookie != source->cookie) return NULL;\n",
                "    if (!slot->used) return NULL;\n",
                1,
            ),
        ),
    ),
    (
        "M28",
        "skip expected session check",
        (
            (
                "    if (!irs_same(expected->boot_session, slot->boot_session,\n"
                "                  sizeof(expected->boot_session)) ||\n"
                "        expected->boot_session_generation != slot->boot_session_generation)\n"
                "        return YUDI_IRS_ERR_SESSION;\n",
                "",
                1,
            ),
        ),
    ),
    (
        "M29",
        "skip expected ABI check",
        (
            (
                "    if (expected->struct_version != YUDI_IRS_VERSION ||\n"
                "        expected->struct_size != sizeof(*expected))\n"
                "        return YUDI_IRS_ERR_INPUT;\n",
                "",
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
    failures = []
    survivors = []
    temp_root = tempfile.mkdtemp(prefix="yudi-irs-mut-")
    try:
        for ident, description, edits in MUTATIONS:
            work = os.path.join(temp_root, ident)
            os.makedirs(work)
            for name in FILES:
                source_dir = os.path.dirname(HERE) if name == "yudi_rsc_runtime.h" else HERE
                shutil.copy(os.path.join(source_dir, name),
                            os.path.join(work, name))
            source_path = os.path.join(work, "yudi_icc_release_source.c")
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
            build = run([
                compiler, "-std=c11", "-O0", "-DYUDI_IRS_TRUSTED_PLATFORM",
                "-I", work,
                os.path.join(work, "test_yudi_icc_release_source.c"),
                source_path,
                os.path.join(work, "yudi_icc_lease.c"),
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
