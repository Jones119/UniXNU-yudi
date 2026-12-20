#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Negative tests for check-evidence-consistency.py's eligibility guard.

The guard must reject every non-zero spelling, not just `= 1`. Each case
rewrites one real `stage31_eligible=0;` occurrence in a temporary copy of
porting.toml and asserts the checker exits 1; the zero spellings must stay
green. The real record is never modified.

Usage:
    python3 scripts/yudi-gpu/test-check-evidence-consistency.py
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
PORTING = os.path.join(ROOT, "porting.toml")
CHECKER = os.path.join(HERE, "check-evidence-consistency.py")
ANCHOR = "stage31_eligible=0;"

NONZERO = ["1", "1u", "2", "0x1", "1U", "true"]
ZERO = ["0", "0u", "0x0", "0.0", "false"]


def check(path):
    return subprocess.run([sys.executable, CHECKER, "--porting", path],
                          capture_output=True, text=True)


def main():
    with open(PORTING, "r", encoding="utf-8") as handle:
        original = handle.read()
    if original.count(ANCHOR) < 1:
        # A missing anchor is record/source drift, not a missing host facility:
        # the checker can no longer be proven to reject the non-zero spellings,
        # so this is a real failure (1) and never a 77 "not run" that a caller
        # could report as a missing C compiler.
        print("FAIL: no %r anchor in porting.toml; the negative cases were "
              "not verified (anchor missing)" % ANCHOR, file=sys.stderr)
        return 1

    temp_root = tempfile.mkdtemp(prefix="yudi-s10-evidence-")
    failures = []
    try:
        baseline = check(PORTING)
        if baseline.returncode != 0:
            failures.append("baseline record is not green: rc=%d" %
                            baseline.returncode)
        for value in NONZERO + ZERO:
            path = os.path.join(temp_root, "porting.toml")
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(original.replace(ANCHOR,
                                             "stage31_eligible=%s;" % value, 1))
            result = check(path)
            want_red = value in NONZERO
            if want_red:
                ok = result.returncode == 1 and \
                    "written non-zero" in result.stderr
            else:
                ok = result.returncode == 0
            print("%s stage31_eligible=%-5s rc=%d" %
                  ("PASS" if ok else "FAIL", value, result.returncode))
            if not ok:
                failures.append("stage31_eligible=%s rc=%d" %
                                (value, result.returncode))
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)

    for failure in failures:
        print("FAIL: " + failure, file=sys.stderr)
    if failures:
        return 1
    print("PASS: eligibility guard catches %d non-zero spellings and accepts "
          "%d zero spellings" % (len(NONZERO), len(ZERO)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
