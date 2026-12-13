#!/usr/bin/env python3
"""Static conformance check for the Adreno user-client wire contract.

Verifies, without a kernel build or GPU:
  * the ABI method enum is contiguous 1..18;
  * the 18-entry publish dispatch table matches the ABI record sizes;
  * the 14-entry service dispatch table is the expected direct-subset;
  * inputSize()/outputSize() agree with the publish table for methods 1..16;
  * methods 17/18 are handled by the AGX publish wrapper before the core
    dispatcher, while the mailbox and NativeAdrenoUserClient core paths do not
    implement them;
  * method 16 likewise has an AGX-wrapper import path but an unsupported core
    case, and method 15 is absent from the 14-entry service direct table;
  * the tunnel magic is present in both the driver and the frontend/test mirror;
  * the mirror source hash in fake_transport_test.cpp matches the real header.

Exit code is non-zero only for a core mismatch. Known gaps are printed with GAP.
"""
import hashlib
import json
import os
import re
import sys
from pathlib import Path

WORKTREE = Path(__file__).resolve().parents[2]
UNIXNU = Path(os.environ.get("UNIXNU", WORKTREE.parents[1] / "UniXNU")).resolve()
DRIVER = UNIXNU / "drivers" / "Adreno740"
METAL = UNIXNU / "drivers" / "AdrenoMetal"

NAMES = {
    1: "Query", 2: "BoAlloc", 3: "BoMap", 4: "BoFree", 5: "Submit", 6: "WaitFence",
    7: "GetTimestamp", 8: "GetStatus", 9: "SetMetadata", 10: "GetMetadata",
    11: "CreateQueue", 12: "CloseQueue", 13: "BoCpuMap", 14: "BoCpuUnmap",
    15: "GetDeviceInfo", 16: "BoImport", 17: "SetPriority", 18: "Note",
}

EXPECTED = {
    1: ("0", "NativeAdrenoAbiParams"),
    2: ("NativeAdrenoAbiBoAlloc", "NativeAdrenoAbiBoAllocReply"),
    3: ("NativeAdrenoAbiBoMap", "NativeAdrenoAbiBoMapReply"),
    4: ("NativeAdrenoAbiBoFree", "0"),
    5: ("NativeAdrenoAbiSubmit", "NativeAdrenoAbiSubmitReply"),
    6: ("NativeAdrenoAbiWaitFence", "0"),
    7: ("0", "NativeAdrenoAbiTimestamp"),
    8: ("0", "NativeAdrenoAbiStatus"),
    9: ("NativeAdrenoAbiMetadata", "0"),
    10: ("NativeAdrenoAbiMetadata", "NativeAdrenoAbiMetadata"),
    11: ("NativeAdrenoAbiQueue", "NativeAdrenoAbiQueueReply"),
    12: ("NativeAdrenoAbiQueue", "0"),
    13: ("NativeAdrenoAbiBoCpuMap", "NativeAdrenoAbiBoCpuMapReply"),
    14: ("NativeAdrenoAbiBoCpuUnmap", "0"),
    15: ("0", "NativeAdrenoAbiDeviceInfo"),
    16: ("NativeAdrenoAbiBoImport", "NativeAdrenoAbiBoAllocReply"),
    17: ("NativeAdrenoAbiPriority", "0"),
    18: ("NativeAdrenoAbiNote", "0"),
}

MIRROR_SHA = "6cd762e0dce1ab37b7365b45d97898e88bb0cb84effbd5443abcfabf4292795d"
TABLE_RE = re.compile(r"\{\s*&action\s*,\s*(\d+)\s*,\s*([^,]+?)\s*,\s*(\d+)\s*,\s*([^}]+?)\s*\}")
CASE_RE = re.compile(r"((?:\s*case\s+NativeAdrenoMethod(\w+)\s*:\s*)+)return\s+([^;]+);")


def norm(expr):
    expr = expr.strip()
    if expr == "0":
        return "0"
    m = re.fullmatch(r"sizeof\s*\(\s*(\w+)\s*\)", expr)
    return m.group(1) if m else expr


def parse_tables(path):
    text = path.read_text()
    tables = []
    for block in re.findall(r"static const IOExternalMethodDispatch table\[\]=\{(.*?)\};", text, re.S):
        rows = []
        for m in TABLE_RE.finditer(block):
            rows.append((norm(m.group(2)), norm(m.group(4))))
        tables.append(rows)
    return tables


def parse_sizes(path):
    text = path.read_text()
    result = {}
    for fn, body in re.findall(r"size_t NativeAdrenoUserClient::(inputSize|outputSize)\(uint32_t method\)\s*\{(.*?)\n\}", text, re.S):
        mapping = {}
        for cases, value in re.findall(r"((?:\s*case\s+NativeAdrenoMethod\w+\s*:\s*)+)return\s+([^;]+);", body):
            for name in re.findall(r"case\s+NativeAdrenoMethod(\w+)", cases):
                mapping[name] = norm(value)
        result[fn] = mapping
    return result


def main():
    failures = []
    gaps = []

    abi = (DRIVER / "NativeAdrenoABI.h").read_text()
    enum = {int(v): n for n, v in re.findall(r"NativeAdrenoMethod(\w+)\s*=\s*(\d+)", abi)}
    if enum != {v: NAMES[v] for v in NAMES}:
        failures.append(f"ABI enum mismatch: {enum}")
    print(f"PASS abi-enum: methods 1..18 = {', '.join(NAMES[v] for v in sorted(NAMES))}")

    service_tables = parse_tables(DRIVER / "NativeAdrenoService.cpp")
    publish_path = DRIVER / "NativeAdrenoPublish.cpp"
    publish_text = publish_path.read_text()
    publish_tables = parse_tables(publish_path)
    if len(service_tables) != 1 or len(publish_tables) != 1:
        failures.append(f"expected one table each, got service={len(service_tables)} publish={len(publish_tables)}")
        print("\n".join(failures), file=sys.stderr)
        return 1
    service, publish = service_tables[0], publish_tables[0]
    if len(service) != 14:
        failures.append(f"service table has {len(service)} entries, expected 14")
    if len(publish) != 18:
        failures.append(f"publish table has {len(publish)} entries, expected 18")
    for i, (si, so) in enumerate(publish, 1):
        if (si, so) != EXPECTED[i]:
            failures.append(f"publish slot {i} ({NAMES[i]}) = ({si},{so}), expected {EXPECTED[i]}")
    for i, (si, so) in enumerate(service, 1):
        if (si, so) != EXPECTED[i]:
            failures.append(f"service slot {i} ({NAMES[i]}) = ({si},{so}), expected {EXPECTED[i]}")
    print(f"PASS dispatch: service=14 entries, publish=18 entries, all wire sizes match ABI")

    sizes_path = DRIVER / "NativeAdrenoUserClient.cpp"
    sizes_text = sizes_path.read_text()
    sizes = parse_sizes(sizes_path)
    if set(sizes) != {"inputSize", "outputSize"}:
        failures.append(f"missing size switches: {sorted(sizes)}")
    for i in range(1, 17):
        name = NAMES[i]
        got_in, got_out = sizes["inputSize"].get(name), sizes["outputSize"].get(name)
        exp_in, exp_out = EXPECTED[i]
        if (got_in, got_out) != (exp_in, exp_out):
            failures.append(f"{name}: inputSize/outputSize = ({got_in},{got_out}), expected ({exp_in},{exp_out})")
    for i in (17, 18):
        name = NAMES[i]
        if NAMES[i] in sizes["inputSize"] or NAMES[i] in sizes["outputSize"]:
            failures.append(f"{name}: size switch changed; re-review METAL-5 instead of assuming wrapper-only handling")
        if f"if(method==NativeAdrenoMethod{name})" not in publish_text:
            failures.append(f"{name}: AGX publish wrapper entry disappeared; update METAL-5")
        gaps.append(f"{name} (method {i}): implemented only in AGXDeviceUserClient::runTimed before runCore; "
                    f"no size switch/core case, so mailbox and NativeAdrenoGpuClient paths reject it")
    print("PASS sizes: inputSize/outputSize match the publish table for methods 1..16")

    driver_tunnel = "NativeAdrenoTunnelMagic=0x4e544e4c" in (DRIVER / "NativeAdrenoPublish.cpp").read_text()
    test_tunnel = "kTunnelMagic = 0x4e544e4c" in (
        WORKTREE / "components" / "AdrenoMetal" / "tests" / "fake_transport_test.cpp").read_text()
    if not (driver_tunnel and test_tunnel):
        failures.append("tunnel magic missing in driver or fake transport test")
    print("PASS tunnel: 'NTNL' magic in driver and in fake transport tunnel path")

    mirror_path = METAL / "NativeAdrenoUserTest.h"
    mirror_sha = hashlib.sha256(mirror_path.read_bytes()).hexdigest()
    if mirror_sha != MIRROR_SHA:
        failures.append(f"NativeAdrenoUserTest.h changed ({mirror_sha}); re-mirror Gpu/runTest in fake_transport_test.cpp")
    print(f"PASS mirror: NativeAdrenoUserTest.h sha256={mirror_sha}")

    # Header and JSON must stay one profile, not two drifting copies.
    header = (WORKTREE / "components" / "AdrenoMetal" / "NativeAdrenoChipProfile.h").read_text()
    block = re.search(r"kYudiA730v3\s*=\s*\{(.*?)\n\};", header, re.S)
    if not block:
        failures.append("kYudiA730v3 initializer not found")
    else:
        for literal, label in (
                ('"Adreno730v3"', "model"),
                ('"qcom,adreno-gpu-gen7-4-0"', "compatible"),
                ("0x07030002u", "chip id"),
                ("725,", "fd_dev_id"),
                ("2u << 20", "gmem"),
                ("16,", "highest bank bit"),
                ("4,", "ubwc"),
                ("13,", "power levels"),
                ("11,", "initial pwrlevel")):
            if literal not in block.group(1):
                failures.append(f"chip profile header missing {label} literal {literal}")
    profile = json.loads((WORKTREE / "metal" / "reports" / "chip-profile-yudi-a730v3.json").read_text())
    gp = profile["gpu"]
    expected_profile = {
        "model": "Adreno730v3", "compatible": "qcom,adreno-gpu-gen7-4-0", "chip_id": "0x07030002",
        "fd_dev_id": 725, "gmem_bytes": 2097152, "highest_bank_bit": 16, "ubwc_version": 4,
        "power_levels_count": 13, "initial_pwrlevel": 11,
    }
    for key, value in expected_profile.items():
        actual = gp["compatible"][0] if key == "compatible" else gp[key]
        if actual != value:
            failures.append(f"chip profile JSON {key}={actual!r}, header/profile expects {value!r}")
    print("PASS profile-source: header and chip-profile JSON agree (A730v3/gen7-4-0, 13 levels, level 11)")

    if "case NativeAdrenoMethodGetDeviceInfo:" not in sizes_text:
        failures.append("GetDeviceInfo: core dispatch implementation disappeared; update METAL-5")
    if "case NativeAdrenoMethodBoImport:\n        status=kIOReturnUnsupported;" not in sizes_text.replace("\r", ""):
        failures.append("BoImport: expected explicit unsupported core case; update METAL-5")
    if "if(method==NativeAdrenoMethodBoImport)" not in publish_text:
        failures.append("BoImport: AGX wrapper import path disappeared; update METAL-5")
    gaps.append("GetDeviceInfo (method 15): core + AGX/tunnel implemented; absent from NativeAdrenoService's 14-entry direct table, so that service rejects selector 15")
    gaps.append("BoImport (method 16): AGX wrapper calls core_->importBo; NativeAdrenoUserClient::dispatch has an explicit unsupported case, so mailbox/direct NativeAdrenoGpuClient paths cannot import")
    for gap in gaps:
        print(f"GAP  {gap}")

    if failures:
        for failure in failures:
            print(f"FAIL {failure}", file=sys.stderr)
        return 1
    print("PASS abi-contract: no core mismatch; gaps are reported above and in metal/reports/missing-selectors-structures.md")
    return 0


if __name__ == "__main__":
    sys.exit(main())
