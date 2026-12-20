#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Check the evidence record in porting.toml without changing any value.

Validated:
  * every kind="device" entry carries artifact_committed, artifact_pending,
    artifact_sha256, image_pending and image_sha256 as greppable key = value;
  * SHA-256 fields are 64 lowercase hex digits or UNKNOWN;
  * pending/UNKNOWN semantics: artifact_pending=true requires UNKNOWN, a
    settled artifact requires a hash; any UNKNOWN image_sha256,
    image_kernel_sha256 or image_boot_sha256 requires image_pending=true, and
    image_pending=false forbids UNKNOWN in all three image fields (a missing
    or empty image_kernel_sha256/image_boot_sha256 counts as UNKNOWN);
  * a committed artifact reference exists and its bytes match the recorded hash;
  * device evidence references are unique;
  * the three stage31 eligibilities and release_ready() are never assigned or
    written any non-zero spelling (1, 1u, 2, 0x1, 1.0, true, yes).

It never edits porting.toml and never promotes a status. Usage:
    python3 scripts/yudi-gpu/check-evidence-consistency.py [--porting PATH]
    python3 scripts/yudi-gpu/test-check-evidence-consistency.py  # negatives

Exit codes: 0 = consistent, 1 = violation, 2 = unreadable record.
"""
import argparse
import hashlib
import os
import re
import sys

try:
    import tomllib
except ModuleNotFoundError:  # pragma: no cover - Python < 3.11
    print("NOT_RUN: tomllib is unavailable (Python 3.11+ required)",
          file=sys.stderr)
    sys.exit(2)

DEFAULT = os.path.join(os.path.dirname(os.path.dirname(
    os.path.dirname(os.path.abspath(__file__)))), "porting.toml")
ROOT = os.path.dirname(DEFAULT)
HEX64 = re.compile(r"^[0-9a-f]{64}$")
FIELD = r'\b%s\s*=\s*"?(%s)"?\s*(?=[;,.()]|\s|$)'
IMAGE_KEYS = ("image_sha256", "image_kernel_sha256", "image_boot_sha256")
ZERO_TOKENS = (
    "release_ready",
    "stage31_release_eligible",
    "scoped_transfer_eligible",
    "global_commit_eligible",
    # Census spellings used in the device records.
    "stage31_eligible",
    "commit_eligible",
)


def field(text, key, value_pattern):
    """Return the last match: the structured key = value block ends a result."""
    matches = re.findall(FIELD % (re.escape(key), value_pattern), text)
    return matches[-1] if matches else None


def image_field(text, key):
    """Return the last raw value of an image hash field, or None when absent.

    The value pattern is deliberately loose so a malformed hash is reported
    instead of being mistaken for a missing optional field.
    """
    matches = re.findall(
        r'\b%s\s*=\s*"?([^";]*)"?\s*(?=[;,.()]|\s|$)' % re.escape(key), text)
    return matches[-1].strip() if matches else None


def check_hash(errors, where, key, value, pending):
    if value is None:
        errors.append("%s: missing %s" % (where, key))
        return
    if value == "UNKNOWN":
        if not pending:
            errors.append("%s: %s is UNKNOWN but pending is false" %
                          (where, key))
        return
    if not HEX64.match(value):
        errors.append("%s: %s is not 64 lowercase hex or UNKNOWN: %r" %
                      (where, key, value))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--porting", default=DEFAULT)
    args = parser.parse_args()
    path = os.path.abspath(args.porting)
    try:
        with open(path, "rb") as handle:
            record = tomllib.load(handle)
    except (OSError, tomllib.TOMLDecodeError) as exc:
        print("ERROR: cannot read %s: %s" % (path, exc), file=sys.stderr)
        return 2

    errors = []
    device = 0
    refs = {}
    pending_artifacts = 0
    pending_images = 0
    committed = 0

    for area in record.get("area", []):
        area_id = area.get("id", "?")
        for entry in area.get("evidence", []):
            reference = entry.get("reference", "")
            if not reference:
                errors.append("area %s: evidence without reference" % area_id)
                continue
            if entry.get("kind") != "device":
                continue
            refs.setdefault(reference, []).append(area_id)
            device += 1
            where = "area %s evidence %s" % (area_id, reference)
            text = entry.get("result", "")

            committed_raw = field(text, "artifact_committed", r"(?:true|false)")
            artifact_pending_raw = field(text, "artifact_pending",
                                         r"(?:true|false)")
            image_pending_raw = field(text, "image_pending",
                                      r"(?:true|false)")
            artifact_sha = field(text, "artifact_sha256",
                                 r"(?:UNKNOWN|[0-9a-f]{64})")
            image_hashes = {key: image_field(text, key)
                            for key in IMAGE_KEYS}

            for key, value in (
                ("artifact_committed", committed_raw),
                ("artifact_pending", artifact_pending_raw),
                ("image_pending", image_pending_raw),
            ):
                if value is None:
                    errors.append("%s: missing %s" % (where, key))

            is_committed = committed_raw == "true"
            artifact_pending = artifact_pending_raw == "true"
            image_pending = image_pending_raw == "true"
            if artifact_pending:
                pending_artifacts += 1
            if image_pending:
                pending_images += 1
            if is_committed:
                committed += 1

            if is_committed and artifact_pending:
                errors.append("%s: committed artifact cannot be pending" % where)
            if artifact_pending and artifact_sha != "UNKNOWN":
                errors.append("%s: artifact_pending=true requires UNKNOWN hash" %
                              where)
            if artifact_pending is False and artifact_pending_raw is not None \
                    and artifact_sha == "UNKNOWN":
                errors.append("%s: artifact_pending=false requires a hash" %
                              where)
            unknown_images = []
            for key in IMAGE_KEYS:
                value = image_hashes[key]
                if key in ("image_kernel_sha256", "image_boot_sha256"):
                    # A missing or empty optional image field is not settled
                    # evidence: keep it UNKNOWN so image_pending must stay true.
                    if value is None or value == "":
                        unknown_images.append(key)
                        continue
                elif value is None:
                    errors.append("%s: missing image_sha256" % where)
                    continue
                elif value == "":
                    errors.append(
                        "%s: image_sha256 is not 64 lowercase hex or UNKNOWN: %r"
                        % (where, value))
                    continue
                if value == "UNKNOWN":
                    unknown_images.append(key)
                elif not HEX64.match(value):
                    errors.append(
                        "%s: %s is not 64 lowercase hex or UNKNOWN: %r" %
                        (where, key, value))
            if image_pending_raw is not None and not image_pending and \
                    unknown_images:
                errors.append(
                    "%s: image_pending=false but %s is UNKNOWN" %
                    (where, ", ".join(unknown_images)))
            check_hash(errors, where, "artifact_sha256", artifact_sha,
                       True if artifact_pending else is_committed)

            if is_committed:
                artifact_path = os.path.join(ROOT, reference)
                if not os.path.isfile(artifact_path):
                    errors.append("%s: committed artifact %s is missing" %
                                  (where, reference))
                elif artifact_sha and HEX64.match(artifact_sha):
                    with open(artifact_path, "rb") as handle:
                        digest = hashlib.sha256(handle.read()).hexdigest()
                    if digest != artifact_sha:
                        errors.append("%s: artifact hash mismatch: %s != %s" %
                                      (where, digest, artifact_sha))

    for reference, areas in refs.items():
        if len(areas) > 1:
            errors.append("duplicate evidence reference %r in areas %s" %
                          (reference, ", ".join(areas)))

    # Eligibility / release_ready must not be written non-zero. Any numeric
    # literal other than zero (1, 1u, 2, 0x1, 1.0, true, yes) is a violation;
    # only 0, 0u, 0x0, 0.0, false and no/off are accepted.
    with open(path, "r", encoding="utf-8") as handle:
        raw = handle.read()
    assignment = re.compile(
        r"\b(%s)\b\s*(?:\(\s*\))?\s*(?:=|:)\s*[\"']?([0-9A-Za-z_.+-]+)"
        % "|".join(ZERO_TOKENS))
    for match in assignment.finditer(raw):
        token, value = match.group(1), match.group(2)
        low = value.strip().lower()
        if low in ("true", "yes", "on"):
            nonzero = True
        elif low in ("false", "no", "off"):
            nonzero = False
        else:
            core = low.rstrip("ulf")
            try:
                nonzero = int(core, 0) != 0
            except ValueError:
                try:
                    nonzero = float(core) != 0.0
                except ValueError:
                    continue
        if nonzero:
            line = raw.count("\n", 0, match.start()) + 1
            errors.append("%s is written non-zero at line %d: %r" %
                          (token, line, match.group(0)))

    print("stage10 evidence consistency: %d device entries, "
          "%d committed artifacts, %d pending artifacts, %d pending images, "
          "%d unique references" %
          (device, committed, pending_artifacts, pending_images, len(refs)))
    print("stage10 evidence consistency: eligibilities/release_ready checked:"
          " %s" % ", ".join(ZERO_TOKENS))
    if errors:
        for error in errors:
            print("FAIL: " + error, file=sys.stderr)
        return 1
    print("PASS: stage10 evidence record is consistent (read-only check)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
