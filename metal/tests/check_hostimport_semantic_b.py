#!/usr/bin/env python3
"""Host static check for the pending HostImport semantic B patch.

Checks out Adreno740 at the pinned commit in a temporary directory, applies the
semantic B patch with real `git apply`, asserts the resulting source contract,
and runs the existing Python ABI/evidence checks against that applied tree.
It never modifies the task repository, component pins or submodules and does
not build a kernel, run a driver or prove any hardware/Metal capability.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PATCH = ROOT / "metal" / "patches" / "adreno740-hostimport-semantic-b.patch"
METAL_PATCH = ROOT / "metal" / "patches" / "adreno-metal-yudi-a730.patch"

ADRENO740_URL = "https://github.com/UniXNU/Adreno740.git"
ADRENO740_PIN = "2962e289c9690aeb668072c170679e6fb28bf8de"
ADRENO740_TREE = "76d86591a0f060d619e12d6c99291af4718ebf59"
ADRENOMETAL_URL = "https://github.com/UniXNU/AdrenoMetal.git"
ADRENOMETAL_BASE = "b25e48e51dfdf4b3889ede6e701ab7dd59929a03"


def fail(message):
    print(f"FAIL {message}", file=sys.stderr)
    return False


def run(cmd, cwd=None, env=None, echo=True):
    if echo:
        print("$ " + " ".join(str(part) for part in cmd))
    result = subprocess.run(cmd, cwd=cwd, env=env, text=True, capture_output=True)
    if result.stdout and echo:
        sys.stdout.write(result.stdout)
    if result.returncode != 0:
        if result.stderr:
            sys.stderr.write(result.stderr)
        raise RuntimeError(f"command failed rc={result.returncode}: {' '.join(map(str, cmd))}")
    return result


def checkout_pin(dst, source, pin):
    run(["git", "clone", "-q", "--no-checkout", source, str(dst)])
    try:
        run(["git", "-C", str(dst), "checkout", "-q", "--detach", pin])
    except RuntimeError:
        run(["git", "-C", str(dst), "fetch", "-q", "--depth", "1", "origin", pin])
        run(["git", "-C", str(dst), "checkout", "-q", "--detach", "FETCH_HEAD"])
    head = run(["git", "-C", str(dst), "rev-parse", "HEAD"]).stdout.strip()
    if head != pin:
        raise RuntimeError(f"checkout mismatch: {head} != {pin}")


def check_source_contract(driver):
    failures = []

    abi = (driver / "NativeAdrenoABI.h").read_text()
    if "NativeAdrenoParamsHostImport = 1" not in abi:
        failures.append("ABI flag NativeAdrenoParamsHostImport disappeared")
    if "core, mailbox and direct service clear it" not in abi:
        failures.append("ABI comment does not state core/mailbox/service HostImport=0")

    userclient = (driver / "NativeAdrenoUserClient.cpp").read_text().replace("\r", "")
    query = re.search(r"IOReturn NativeAdrenoUserClient::query\(NativeAdrenoAbiParams \*params\)\s*\{(.*?)\n\}", userclient, re.S)
    if not query:
        failures.append("core NativeAdrenoUserClient::query() not found")
    else:
        body = query.group(1)
        if "params->flags=NativeAdrenoParamsHostImport|" in body:
            failures.append("core query() still sets HostImport unconditionally")
        if "params->flags=(ownedCoherent()?NativeAdrenoParamsOwnedCoherent:0u)|" not in body:
            failures.append("core query() no longer preserves owned-coherent/memory-pressure flags")
        if "max_bo_bytes=maxBoBytes()" not in body:
            failures.append("core query() max_bo_bytes calculation missing")
    if "case NativeAdrenoMethodBoImport:\n        status=kIOReturnUnsupported;" not in userclient:
        failures.append("core dispatch(16) is not explicitly unsupported")

    publish = (driver / "NativeAdrenoPublish.cpp").read_text().replace("\r", "")
    if "void *task=current_task();" not in publish:
        failures.append("wrapper BoImport does not obtain current_task()")
    if "const bool capable=live_ && !handoffOnly_ && !kernel_ && core_;" not in publish:
        failures.append("wrapper BoImport capability gate is missing")
    if "task?core_->importBo(&request,task,&reply):kIOReturnBadArgument" not in publish:
        failures.append("wrapper BoImport does not require a calling task")
    if "if(capable)static_cast<NativeAdrenoAbiParams *>(output)->flags|=NativeAdrenoParamsHostImport;" not in publish:
        failures.append("wrapper Query does not set HostImport only on a successful capable reply")
    if "const bool capable=live_ && !handoffOnly_ && !kernel_ && core_ && current_task();" not in publish:
        failures.append("wrapper Query capability gate is missing task/connection checks")
    if "method==NativeAdrenoMethodBoImport" not in publish:
        failures.append("wrapper BoImport entry disappeared")

    service = (driver / "NativeAdrenoService.cpp").read_text()
    if "NativeAdrenoParamsHostImport" in service:
        failures.append("independent service should not advertise HostImport")

    tests = (driver / "tests" / "test_userclient.cpp").read_text()
    if tests.count("!(params.flags&NativeAdrenoParamsHostImport)") < 2:
        failures.append("core host test does not expect Query HostImport=0")
    if "!(dispatched.flags&NativeAdrenoParamsHostImport)" not in tests:
        failures.append("core host test does not expect dispatch(Query) HostImport=0")
    if "NativeAdrenoMethodBoImport" not in tests:
        failures.append("host test lost BoImport coverage")

    hostsim = (driver / "tests" / "hostsim" / "host_gpu_service.cpp").read_text()
    if "HOSTSIM_HOST_IMPORT" not in hostsim:
        failures.append("hostsim does not expose explicit HostImport profiles")
    if "flags|=NativeAdrenoParamsHostImport" not in hostsim:
        failures.append("hostsim wrapper does not declare HostImport explicitly")

    patch_text = PATCH.read_text()
    for forbidden in ("Diting", "22H374", "NativeAdrenoService.cpp"):
        if forbidden in patch_text:
            failures.append(f"patch unexpectedly contains {forbidden}")
    for failure in failures:
        fail(failure)
    return not failures


def run_existing_static_checks(tmp, driver, metal_dir):
    """Run existing check_abi_contract.py and check_evidence_boundaries.py."""
    failures = []

    sandbox = tmp / "checkroot"
    worktree = sandbox / "UniXNU-yudi"
    (worktree / "metal" / "tests").mkdir(parents=True)
    (worktree / "metal" / "reports").mkdir(parents=True)
    shutil.copy2(ROOT / "metal" / "tests" / "check_abi_contract.py",
                 worktree / "metal" / "tests" / "check_abi_contract.py")
    shutil.copy2(ROOT / "metal" / "reports" / "chip-profile-yudi-a730v3.json",
                 worktree / "metal" / "reports" / "chip-profile-yudi-a730v3.json")
    shutil.copytree(metal_dir, worktree / "components" / "AdrenoMetal",
                    ignore=shutil.ignore_patterns(".git"))

    unixnu = sandbox / "UniXNU"
    drivers = unixnu / "drivers"
    drivers.mkdir(parents=True)
    shutil.copytree(driver, drivers / "Adreno740", ignore=shutil.ignore_patterns(".git"))
    shutil.copytree(metal_dir, drivers / "AdrenoMetal", ignore=shutil.ignore_patterns(".git"))

    env = os.environ.copy()
    env["UNIXNU"] = str(unixnu)
    try:
        run([sys.executable, str(worktree / "metal" / "tests" / "check_abi_contract.py")], env=env)
    except RuntimeError as exc:
        fail(str(exc))
        failures.append("existing check_abi_contract.py failed")

    try:
        run([sys.executable, str(ROOT / "metal" / "tests" / "check_evidence_boundaries.py")], cwd=ROOT)
    except RuntimeError as exc:
        fail(str(exc))
        failures.append("existing check_evidence_boundaries.py failed")
    return not failures


def main():
    if not PATCH.exists() or not METAL_PATCH.exists():
        fail("required patch file is missing")
        return 1

    with tempfile.TemporaryDirectory(prefix="hostimport-semantic-b.") as tmp_name:
        tmp = Path(tmp_name)
        driver = tmp / "Adreno740"
        metal_dir = tmp / "AdrenoMetal"

        try:
            checkout_pin(driver, os.environ.get("ADRENO740_REPO", ADRENO740_URL), ADRENO740_PIN)
            tree = run(["git", "-C", str(driver), "rev-parse", "HEAD^{tree}"]).stdout.strip()
            if tree != ADRENO740_TREE:
                fail(f"Adreno740 tree mismatch: {tree} != {ADRENO740_TREE}")
                return 1
            print(f"PASS checkout: Adreno740 @ {ADRENO740_PIN} tree {tree}")

            run(["git", "-C", str(driver), "apply", "--check", str(PATCH)])
            print("PASS apply-check: semantic B patch applies to pinned Adreno740")
            run(["git", "-C", str(driver), "apply", str(PATCH)])
            print("PASS apply: semantic B patch applied in temporary checkout")
            run(["git", "-C", str(driver), "diff", "--check"])
            changed = set(run(["git", "-C", str(driver), "diff", "--name-only"]).stdout.splitlines())
            expected = {
                "NativeAdrenoABI.h", "NativeAdrenoPublish.cpp",
                "NativeAdrenoUserClient.cpp", "NativeAdrenoUserClient.h",
                "tests/hostsim/host_gpu_service.cpp", "tests/test_userclient.cpp",
            }
            if changed != expected:
                fail(f"applied file set mismatch: {sorted(changed)} != {sorted(expected)}")
                return 1
            print(f"PASS diff-check: {len(changed)} files changed; service/mailbox paths untouched")

            checkout_pin(metal_dir, os.environ.get("ADRENO_METAL_REPO", ADRENOMETAL_URL), ADRENOMETAL_BASE)
            print(f"PASS checkout: AdrenoMetal @ {ADRENOMETAL_BASE} for existing ABI check fixtures")
            run(["git", "-C", str(metal_dir), "apply", "--check", str(METAL_PATCH)])
            run(["git", "-C", str(metal_dir), "apply", str(METAL_PATCH)])
        except RuntimeError as exc:
            fail(str(exc))
            return 1

        if not check_source_contract(driver):
            print("FAIL hostimport-semantic-b: source contract mismatch", file=sys.stderr)
            return 1
        print("PASS hostimport-semantic-b: core Query clears HostImport; wrapper gates Query/16 on a live task; service untouched")

        if not run_existing_static_checks(tmp, driver, metal_dir):
            print("FAIL hostimport-semantic-b: existing static/ABI checks failed", file=sys.stderr)
            return 1
        print("PASS existing-checks: check_abi_contract.py and check_evidence_boundaries.py")

        compilers = [name for name in ("clang++", "g++", "c++") if shutil.which(name)]
        if not compilers:
            print("NOTE compile: no C++ compiler found in PATH; Adreno740 host tests were not compiled or run")
        else:
            print(f"NOTE compile: C++ compiler available ({', '.join(compilers)}), but this check only runs static/ABI checks; no host test binary was built or run")
    return 0


if __name__ == "__main__":
    sys.exit(main())
