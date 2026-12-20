#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Negative tests for check-evidence-consistency.py's structural guards.

The eligibility guard must reject every non-zero spelling, not just `= 1`.
Each case rewrites one real `stage31_eligible=0;` occurrence in a temporary
copy of porting.toml and asserts the checker exits 1; the zero spellings must
stay green. The image guard must reject any UNKNOWN image_sha256,
image_kernel_sha256 or image_boot_sha256 while image_pending=false, and accept
a settled set of hashes with image_pending=false. A missing or empty
image_kernel_sha256/image_boot_sha256 counts as UNKNOWN and stays legal while
image_pending=true, while an empty image_sha256 is a format error (reported as
such, never as a missing field). The real record is never modified.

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

# Raw (TOML-escaped) fragments from the real record. Each anchor is used once.
KERNEL_PENDING = ('image_kernel_sha256 = \\"UNKNOWN\\"; '
                  'image_pending = true.')
BOOT_PENDING = ('image_boot_sha256 = \\"dce319bc642a8d28f0f62f5b61827b0a59'
                '38acca1d3e92e8fa2c9b7d55959b2a\\" (boot as declared by the '
                'maintainer); image_kernel_sha256 = \\"UNKNOWN\\"; '
                'image_pending = true.')
UNKNOWN_IMAGE_PENDING = ('image_sha256 = \\"UNKNOWN\\"; '
                         'image_pending = true.')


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

        hex64 = "a" * 64
        # (label, record text, want_red, required stderr needles, forbidden
        # stderr needles). The forbidden list is what separates a format error
        # from a missing field: both messages name the same key, so matching the
        # bare field name would accept either one.
        image_cases = [
            (
                "kernel UNKNOWN + pending=false",
                original.replace(
                    KERNEL_PENDING,
                    'image_kernel_sha256 = \\"UNKNOWN\\"; '
                    'image_pending = false.', 1),
                True,
                ("image_kernel_sha256",),
                (),
            ),
            (
                "boot UNKNOWN + pending=false",
                original.replace(
                    BOOT_PENDING,
                    'image_boot_sha256 = \\"UNKNOWN\\" (boot as declared by '
                    'the maintainer); image_kernel_sha256 = \\"UNKNOWN\\"; '
                    'image_pending = false.', 1),
                True,
                ("image_boot_sha256",),
                (),
            ),
            (
                "image UNKNOWN + pending=false",
                original.replace(
                    UNKNOWN_IMAGE_PENDING,
                    'image_sha256 = \\"UNKNOWN\\"; image_pending = false.', 1),
                True,
                ("image_sha256",),
                (),
            ),
            (
                "kernel missing + pending=false",
                original.replace(KERNEL_PENDING, 'image_pending = false.', 1),
                True,
                ("image_kernel_sha256",),
                (),
            ),
            (
                "kernel empty + pending=false",
                original.replace(
                    KERNEL_PENDING,
                    'image_kernel_sha256 = \\"\\"; image_pending = false.', 1),
                True,
                ("image_kernel_sha256",),
                (),
            ),
            (
                # An empty image_sha256 must be reported as a format error. If
                # image_field() fell back to "no match", the same case would be
                # reported as a missing field instead, hence the forbidden
                # needle below.
                "image empty (format, not missing)",
                original.replace(
                    UNKNOWN_IMAGE_PENDING,
                    'image_sha256 = \\"\\"; image_pending = true.', 1),
                True,
                ("image_sha256 is not 64 lowercase hex or UNKNOWN: ''",),
                ("missing image_sha256",),
            ),
            (
                "kernel hash + pending=true",
                original.replace(
                    KERNEL_PENDING,
                    'image_kernel_sha256 = \\"%s\\"; image_pending = true.' %
                    hex64, 1),
                False,
                (),
                (),
            ),
            (
                "all image hashes + pending=false",
                original.replace(
                    KERNEL_PENDING,
                    'image_kernel_sha256 = \\"%s\\"; image_pending = false.' %
                    hex64, 1),
                False,
                (),
                (),
            ),
            (
                "kernel missing + pending=true",
                original.replace(KERNEL_PENDING, 'image_pending = true.', 1),
                False,
                (),
                (),
            ),
            (
                # The loose image_field() capture returns "" for an empty
                # optional field, so image_pending=true still settles it.
                "kernel empty + pending=true",
                original.replace(
                    KERNEL_PENDING,
                    'image_kernel_sha256 = \\"\\"; image_pending = true.', 1),
                False,
                (),
                (),
            ),
            (
                "boot empty + pending=true",
                original.replace(
                    BOOT_PENDING,
                    'image_boot_sha256 = \\"\\"; image_kernel_sha256 = '
                    '\\"UNKNOWN\\"; image_pending = true.', 1),
                False,
                (),
                (),
            ),
        ]
        for label, text, want_red, needles, forbidden in image_cases:
            path = os.path.join(temp_root, "porting.toml")
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(text)
            result = check(path)
            if want_red:
                ok = result.returncode == 1 and \
                    all(needle in result.stderr for needle in needles)
            else:
                ok = result.returncode == 0
            ok = ok and text != original
            ok = ok and not any(bad in result.stderr for bad in forbidden)
            print("%s image guard: %-32s rc=%d" %
                  ("PASS" if ok else "FAIL", label, result.returncode))
            if not ok:
                failures.append("image guard: %s rc=%d" %
                                (label, result.returncode))
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)

    for failure in failures:
        print("FAIL: " + failure, file=sys.stderr)
    if failures:
        return 1
    print("PASS: eligibility guard catches %d non-zero spellings and accepts "
          "%d zero spellings; image guard cases pass" %
          (len(NONZERO), len(ZERO)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
