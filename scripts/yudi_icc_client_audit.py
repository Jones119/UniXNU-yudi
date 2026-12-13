#!/usr/bin/env python3
"""Reproduce the offline XNU ICC provider/client static inventory.

This auditor never accesses a device. It distinguishes real ICC APIs, direct
RSC/command-db diagnostics, the keyboard regulator writer, pure models and
linked-but-uncalled transport primitives. Absence of matches is scoped to the
listed source roots and cannot prove runtime client completeness.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_OUT = ROOT / "scripts/data/yudi-xnu-icc-client-audit.json"

ICC_API_PATTERNS = {
    "icc_set_bw": r"\bicc_set_bw\s*\(",
    "icc_get_put": r"\b(?:icc_get|icc_put|icc_path_get|icc_of_parse)\s*\(",
    "provider_registration": r"\b(?:icc_add_provider|icc_provider_register|icc_node_add)\s*\(",
    "qcom_provider": r"\bqcom_icc_(?:probe|get_bw_stub|bcm_init|bcm_voter_commit)\s*\(",
}
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".h", ".hpp"}


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def search_sources(roots: list[Path], patterns: dict[str, re.Pattern]) -> dict:
    findings = {name: [] for name in patterns}
    files_scanned = 0
    test_mentions = {name: [] for name in patterns}
    for base in roots:
        if not base.exists():
            continue
        files = [base] if base.is_file() else sorted(
            p for p in base.rglob("*")
            if p.is_file() and p.suffix in SOURCE_SUFFIXES
            and not any(part in {".git", "build", "out"} for part in p.parts)
        )
        for path in files:
            try:
                text = path.read_text(errors="replace")
            except OSError:
                continue
            files_scanned += 1
            for line_number, line in enumerate(text.splitlines(), 1):
                for name, pattern in patterns.items():
                    if pattern.search(line):
                        item = {
                            "path": str(path), "line": line_number,
                            "text": line.strip()[:500],
                        }
                        if (path.name.startswith(("test_", "test-")) or
                                "/tests/" in str(path)):
                            test_mentions[name].append(item)
                        else:
                            findings[name].append(item)
    return {"files_scanned": files_scanned, "findings": findings,
            "test_mentions": test_mentions}


def parse_stock_voter_fdt(path: Path) -> dict:
    """Extract saved stock FDT voter geometry, not an XNU runtime observation."""
    text = path.read_text(errors="replace")

    def node_block(label: str) -> tuple[str, re.Match]:
        match = re.search(rf"(?m)^\s*{re.escape(label)}\s*\{{", text)
        if not match:
            raise ValueError(f"missing FDT node {label}")
        start = match.end()
        depth = 1
        index = start
        while index < len(text) and depth:
            if text[index] == "{":
                depth += 1
            elif text[index] == "}":
                depth -= 1
            index += 1
        if depth:
            raise ValueError(f"unterminated FDT node {label}")
        return text[start:index - 1], match

    def prop(block: str, name: str) -> str | None:
        match = re.search(rf"(?m)^\s*{re.escape(name)}\s*=\s*([^;]+);", block)
        if not match:
            return None
        value = match.group(1).strip()
        if value.startswith("<") and value.endswith(">"):
            value = value[1:-1].strip()
        return value

    def cells(value: str | None) -> list[int]:
        if value is None:
            return []
        return [int(item, 0) for item in re.findall(r"0x[0-9a-fA-F]+|\d+", value)]

    result = {}
    for key, label in (("apps", "rsc@17a00000"), ("display", "rsc@af20000")):
        block, _ = node_block(label)
        regs = cells(prop(block, "reg"))
        config = cells(prop(block, "qcom,tcs-config"))
        if len(config) != 10:
            raise ValueError(f"{label}: expected five tcs-config pairs")
        voter_match = re.search(r"(?m)^\s*bcm_voter\s*\{(.*?)\n\s*\};", block, re.S)
        if not voter_match:
            raise ValueError(f"{label}: missing bcm_voter")
        voter = voter_match.group(1)
        wait_raw = prop(voter, "qcom,tcs-wait")
        phandle = prop(voter, "phandle")
        type_names = {0: "sleep", 1: "wake", 2: "active", 3: "control", 4: "fast"}
        groups = {name: {"type": kind, "count": 0, "offset": 0}
                  for kind, name in type_names.items()}
        total = 0
        seen_types = set()
        for index in range(0, 10, 2):
            kind, count = config[index], config[index + 1]
            if kind not in type_names or kind in seen_types:
                raise ValueError(f"{label}: invalid tcs type sequence")
            seen_types.add(kind)
            groups[type_names[kind]] = {
                "type": kind, "count": count, "offset": total,
            }
            total += count
        result[key] = {
            "label": label,
            "base": regs[0],
            "reg_cells": regs,
            "drv_id": cells(prop(block, "qcom,drv-id"))[0],
            "tcs_offset": cells(prop(block, "qcom,tcs-offset"))[0],
            "tcs_config": config,
            "tcs_config_format": "five {type,count} pairs; offsets assigned in FDT order",
            "tcs_groups": groups,
            "tcs_total": total,
            "tcs_wait_raw": wait_raw,
            # Pinned bcm-voter.c: absent property means ACTIVE_ONLY=3.
            "tcs_wait_mask": cells(wait_raw)[0] if wait_raw else 3,
            "tcs_wait_semantics": "bit mask of buckets requiring completion; bit0 AMC, bit1 WAKE, bit2 SLEEP",
            "phandle": phandle,
            "source": str(path),
            "stock_fdt_observed": True,
            "xnu_runtime_verified": False,
        }
    return result


def build_audit(kernel_symbols: Path | None = None,
                stock_fdt: Path | None = None) -> dict:
    source_roots = [
        ROOT / "scripts",
        ROOT / "drivers",
        ROOT / "src",
    ]
    # The staged tree is searched separately by the caller when present. Its
    # build directories are excluded; generated reports are not source APIs.
    search = search_sources(source_roots, {
        name: re.compile(pattern) for name, pattern in ICC_API_PATTERNS.items()
    })
    keyboard = ROOT / "scripts/YudiKeyboardProbe.cpp"
    gpu = ROOT / "scripts/YudiGpuClockProbe.cpp"
    keyboard_writes = []
    if keyboard.is_file():
        text = keyboard.read_text()
        for match in re.finditer(r"\brpmhRegulatorWrite\s*\(", text):
            line = text.count("\n", 0, match.start()) + 1
            if not any(item["line"] == line for item in keyboard_writes):
                keyboard_writes.append({"path": str(keyboard), "line": line})
    gpu_send_calls = []
    if gpu.is_file():
        text = gpu.read_text()
        for match in re.finditer(r"(?<!int )\byudi_icc_send_batch\s*\(", text):
            line = text.count("\n", 0, match.start()) + 1
            gpu_send_calls.append({"path": str(gpu), "line": line})

    symbols = ""
    if kernel_symbols and kernel_symbols.is_file():
        symbols = kernel_symbols.read_text(errors="replace")
    linked = {
        "kernel_symbols": str(kernel_symbols) if kernel_symbols else None,
        "yudi_icc_send_batch_symbol_present": "_yudi_icc_send_batch" in symbols,
        "yudi_voter_model_symbols_present": "_yudi_vm_recompute" in symbols,
        "yudi_icc_txn_symbols_present": "_yudi_icc_txn_plan" in symbols,
        "qcom_icc_provider_symbols_present": bool(re.search(
            r"_qcom_icc_(?:probe|get_bw_stub|bcm_init)", symbols)),
    }

    clients = [
        {
            "id": "gpu-command-db-and-rsc-diagnostic",
            "category": "controlled_gpu_diagnostic",
            "path": str(gpu),
            "evidence": "stage25/28/29 bind command-db, calculate single-path contributions and read RSC; no icc_set_bw",
            "real_icc_aggregation_client": False,
            "runtime_client_complete": False,
        },
        {
            "id": "keyboard-ldo12-ldo13-regulator",
            "category": "input_keyboard_regulator",
            "path": str(keyboard),
            "evidence": "powerKeyboardSupplies probes TCS0-2 for control/enabled idle then rpmhRegulatorWrite sets wait/msgid/addr/data/enable/trigger, polls COMPLETE and clears enable/wait/IRQ/control for LDO12/LDO13. It is not limited to TCS0.",
            "real_icc_aggregation_client": False,
            "shared_rsc_writer": True,
            "write_semantics": "direct single-command regulator RPMh writes and cleanup; no shared ICC vote aggregation or cross-client lock visible in this file",
            "runtime_invocation_in_route28d": "not established by this audit; stage gating and actual boot path must be checked in session log",
        },
        {
            "id": "offline-voter-model-and-txn",
            "category": "pure_model",
            "path": str(ROOT / "scripts/yudi-gpu"),
            "evidence": "request ledger, aggregation and transaction state machine have no MMIO/transport/send integration",
            "real_icc_aggregation_client": False,
            "runtime_client_complete": False,
        },
    ]
    keyboard_runtime = None
    keyboard_log = ROOT / "logs/yudi-log-22743C62/kmsg-stream.txt"
    if keyboard_log.is_file():
        keyboard_text = keyboard_log.read_text(errors="replace")
        expected_addresses = (0x42e00, 0x42e04, 0x42e08,
                              0x41500, 0x41504, 0x41508)
        acknowledged = {}
        for address in expected_addresses:
            needle = (f"yudi-keyboard: rpmh tcs=0 addr={address:x} "
                      "data=")
            acknowledged[f"0x{address:x}"] = any(
                needle in line and "status=00010101 ok" in line
                for line in keyboard_text.splitlines())
        keyboard_runtime = {
            "session": "22743C62-496D-4957-84F7-9F51A1D5B200",
            "acknowledged_addresses": acknowledged,
            "six_ldo_writes_acknowledged_with_status_00010101": all(
                acknowledged.values()),
            "timing": "six writes at about238.914s, after stage29 TCS snapshot at207-209s",
            "scope": "Proves keyboard regulator writer ran in this session; does not prove ICC ownership, unified locking or later TCS state.",
        }
    voters = None
    if stock_fdt and stock_fdt.is_file():
        voters = parse_stock_voter_fdt(stock_fdt)
    return {
        "schema": 1,
        "scope": "offline source and linked-symbol inventory, not runtime enumeration",
        "stock_voter_fdt": voters,
        "source_roots": [str(path) for path in source_roots],
        "source_search": search,
        "linked_route28d": linked,
        "clients": clients,
        "keyboard_runtime_route28d": keyboard_runtime,
        "lock_domain": {
            "unified_lock_observed_in_xnu": False,
            "must_cover": [
                "keyboard LDO12/LDO13 direct RSC TCS0-2 selection, trigger, completion and cleanup",
                "future apps ICC BCM voter0 request/recompute/commit/wait/cleanup",
                "display voter1 independent RSC and cross-voter ordering",
                "any other direct RPMh/regulator/DCVS writer found outside the scanned roots",
            ],
            "not_proven": [
                "that the keyboard and GPU currently share a mutex",
                "ownership of retained TCS words before or after the keyboard writes",
                "that six status=00010101 reads prove a global generation or DDR commit",
            ],
        },
        "gpu_send_batch_calls": gpu_send_calls,
        "keyboard_regulator_write_sites": keyboard_writes,
        "absence_interpretation": (
            "No matches for Linux ICC provider/client APIs in the searched device "
            "sources means no such implementation was found there. It does not "
            "prove that no other component or runtime client exists outside these "
            "roots, and TCS history cannot reconstruct per-client AB/IB."
        ),
        "all_runtime_clients_complete": False,
        "provider_model_found_in_device_sources": any(
            search["findings"][name] for name in (
                "icc_set_bw", "icc_get_put", "provider_registration", "qcom_provider")),
        "xnu_runtime_provider_enumeration_complete": False,
        "floor_runtime_observed": False,
        "required_future_fields": [
            "client_id", "device/dev_name", "tag", "node/path", "avg_kbps",
            "peak_kbps", "generation", "voter_index", "active/synced state",
            "ownership and lock domain", "source session and observation time",
        ],
        "forbidden_inference": [
            "linked send primitive is not a client request",
            "TCS words are not a current per-client ledger",
            "Android icc_summary/bugreport is not XNU runtime evidence",
            "stock qcom get_bw=0 is not XNU floor observation",
        ],
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--kernel-symbols", type=Path,
                        default=ROOT / "build/yudi-gpu-clock-probe/candidate-route28d/kernel-symbols.txt")
    parser.add_argument("--stock-fdt", type=Path,
                        default=ROOT / "logs/yudi-dram-20261203/runtime.dts")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    audit = build_audit(args.kernel_symbols, args.stock_fdt)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(audit, indent=2, ensure_ascii=False) + "\n")
    summary = {
        "icc_api_counts": {key: len(value) for key, value in audit["source_search"]["findings"].items()},
        "files_scanned": audit["source_search"]["files_scanned"],
        "linked": audit["linked_route28d"],
        "gpu_send_batch_calls": len(audit["gpu_send_batch_calls"]),
        "keyboard_write_sites": len(audit["keyboard_regulator_write_sites"]),
        "output": str(args.output),
    }
    print(json.dumps(summary, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
