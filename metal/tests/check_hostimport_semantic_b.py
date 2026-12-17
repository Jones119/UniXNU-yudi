#!/usr/bin/env python3
"""Static contract check for the pending HostImport semantic B patch.

This reads metal/patches/adreno740-hostimport-semantic-b.patch only. It does
not apply the patch, build a kernel, run a driver, or prove any hardware,
IOSurface, Metal or presentation capability.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PATCH = ROOT / "metal" / "patches" / "adreno740-hostimport-semantic-b.patch"


def main():
    failures = []
    text = PATCH.read_text()
    lines = text.splitlines()
    added = [line[1:] for line in lines if line.startswith("+") and not line.startswith("+++")]
    removed = [line[1:] for line in lines if line.startswith("-") and not line.startswith("---")]
    added_text = "\n".join(added)
    removed_text = "\n".join(removed)

    # Core query() must no longer advertise HostImport unconditionally.
    if any("params->flags=NativeAdrenoParamsHostImport|" in line for line in removed) is False:
        failures.append("patch does not remove unconditional HostImport from core query()")
    if re.search(r"params->flags\s*=\s*NativeAdrenoParamsHostImport", added_text):
        failures.append("patch still sets HostImport unconditionally in core query()")
    if "params->flags=(ownedCoherent()?NativeAdrenoParamsOwnedCoherent:0u)" not in added_text:
        failures.append("core query() must keep owned-coherent/memory-pressure flags without HostImport")

    # Wrapper must gate Query and BoImport with the same task-bearing entry condition.
    capability = "live_ && !handoffOnly_ && !kernel_ && core_"
    query_added = [line for line in added if "NativeAdrenoMethodQuery" in line or "NativeAdrenoParamsHostImport" in line]
    if not any("method==NativeAdrenoMethodQuery" in line for line in query_added):
        failures.append("wrapper query post-processing is missing")
    if not any("flags|=NativeAdrenoParamsHostImport" in line for line in added):
        failures.append("wrapper does not set HostImport only on the successful Query reply")
    if capability not in added_text:
        failures.append("wrapper capability condition (live_/handoffOnly_/kernel_/core_) is missing")
    if "current_task()" not in added_text:
        failures.append("wrapper capability condition does not require a calling task")

    # The core dispatch BoImport rejection and independent service must stay unsupported.
    if "NativeAdrenoService.cpp" in text:
        failures.append("patch unexpectedly changes independent NativeAdrenoService.cpp")
    if re.search(r"^\+.*case NativeAdrenoMethodBoImport:\s*$", text, re.M):
        failures.append("patch must not make core dispatch(16) succeed")
    if "status=kIOReturnUnsupported" not in text and "NativeAdrenoMethodBoImport" not in text:
        failures.append("BoImport context disappeared from patch")

    # Host test expectation must move to core-default-clear; the existing direct importBo vs
    # task-less dispatch(16) checks stay in the unchanged part of the test.
    if "!(params.flags&NativeAdrenoParamsHostImport)" not in added_text:
        failures.append("host test does not expect core Query HostImport=0")

    # This patch must not carry diting or 22H374 material.
    for forbidden in ("Diting", "22H374", "NativeAdrenoABI.h:14", "NativeAdrenoService.cpp"):
        if forbidden in text:
            failures.append(f"unexpected diting/22H374 reference in patch: {forbidden}")

    if failures:
        for failure in failures:
            print(f"FAIL {failure}", file=sys.stderr)
        return 1
    print("PASS hostimport-semantic-b: core Query clears HostImport; wrapper gates Query/16 on a live task; service untouched")
    return 0


if __name__ == "__main__":
    sys.exit(main())
