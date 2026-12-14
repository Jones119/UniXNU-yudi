#!/usr/bin/env python3
"""Offline decoder for the accepted stage40 apps-DRV2 TCS snapshot.

This tool reads census JSON and pinned command-db/topology evidence. It never
accesses a device, emits a sendable command, reconstructs a current voter
aggregate, or proves ownership/generation/freshness/completion.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import sys
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts"
SOURCE_REVISION = "202c7eaa479bdee197467e5e9c044a0d07234bf6"
DEFAULT_DIRECTORY = None  # Optional independent cmd-db directory cross-check.
DEFAULT_TOPOLOGY = SCRIPTS / "data/yudi-gpu-waipio-icc-topology.json"
DEFAULT_KEYBOARD_SOURCE = SCRIPTS / "YudiKeyboardProbe.cpp"

# Existing route27 decoder owns these wire constants and command-db loader.
_HISTORY_PATH = SCRIPTS / "analyze-yudi-rsc-history.py"
_spec = importlib.util.spec_from_file_location(
    "yudi_rsc_history_for_census_decode", _HISTORY_PATH)
assert _spec and _spec.loader
history = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(history)

_CENSUS_PATH = SCRIPTS / "yudi_icc_census_log.py"
_spec = importlib.util.spec_from_file_location(
    "yudi_census_parser_for_decode", _CENSUS_PATH)
assert _spec and _spec.loader
census_parser = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(census_parser)

READ_OK = census_parser.READ_OK
NONEMPTY_FIELDS = ("msgid", "addr", "data", "cmd_status")
KNOWN_MSGID_MASK = 0x00010108
MSGID_WRITE = 1 << 16
MSGID_LENGTH = 8
# include/soc/qcom/tcs.h: all fields except commit/valid/X/Y are reserved.
BCM_PAYLOAD_RESERVED_MASK = ~((3 << 29) | (0x3FFF << 14) | 0x3FFF) & 0xFFFFFFFF
DIRECT_PHASES = {
    "selection", "msgid_write", "addr_write", "data_write", "enable",
    "wait_write", "trigger", "poll", "cleanup",
}
KEYBOARD_RE = re.compile(r"kLdo(12|13)Addr\s*=\s*(0x[0-9a-fA-F]+)")

SOURCE_REFS = {
    "bcm_payload": {
        "project": "MiCode/Xiaomi_Kernel_OpenSource",
        "commit": SOURCE_REVISION,
        "path": "include/soc/qcom/tcs.h",
        "locator": "BCM_TCS_CMD_COMMIT_SHFT/VALID_SHFT/VOTE_X_SHFT/VOTE_Y_SHFT and BCM_TCS_CMD",
    },
    "msgid_status": {
        "project": "MiCode/Xiaomi_Kernel_OpenSource",
        "commit": SOURCE_REVISION,
        "path": "drivers/soc/qcom/rpmh-rsc.c",
        "locator": "CMD_MSGID_LEN=8, RESP_REQ=BIT(8), WRITE=BIT(16), CMD_STATUS_ISSUED=BIT(8), CMD_STATUS_COMPL=BIT(16)",
    },
    "bcm_generation": {
        "project": "MiCode/Xiaomi_Kernel_OpenSource",
        "commit": SOURCE_REVISION,
        "path": "drivers/interconnect/qcom/bcm-voter.c",
        "locator": "tcs_cmd_gen() and tcs_list_gen(); commit/VCD/wait generation only",
    },
    "cmd_db": {
        "project": "yudi read-only cmd-db v3/v4 observation",
        "commit": None,
        "path": "logs/yudi-log-7EDD8F5B/cmd-db-directory.json",
        "locator": "entries[] address/name/slave/index/version; ignored by git",
    },
    "topology": {
        "project": "MiCode/Xiaomi_Kernel_OpenSource",
        "commit": SOURCE_REVISION,
        "path": "drivers/interconnect/qcom/waipio.c",
        "locator": "archived scripts/data/yudi-gpu-waipio-icc-topology.json bcms[].voter_index/command_db",
    },
    "keyboard": {
        "project": "UniXNU-yudi",
        "commit": "a49eff848ffef30bf1d022da63b276df76e8d7bc",
        "path": "scripts/YudiKeyboardProbe.cpp",
        "locator": "kLdo12Addr/kLdo13Addr; static known-writer address candidates only",
    },
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def load_topology(path: Path) -> dict[str, Any]:
    raw = json.loads(path.read_text())
    if raw.get("source", {}).get("commit") != SOURCE_REVISION:
        raise ValueError("topology source revision does not match fixed yudi-t-oss")
    by_name: dict[str, list[dict[str, Any]]] = {}
    for bcm in raw.get("bcms", []):
        command_db = bcm.get("command_db") or {}
        address = command_db.get("address")
        if not isinstance(address, int):
            continue
        item = {
            "name": bcm["name"],
            "voter_index": bcm.get("voter_index"),
            "vcd": command_db.get("vcd"),
            "unit": command_db.get("unit"),
            "width": command_db.get("width"),
            "address": address,
            "variable": bcm.get("variable"),
            "source": dict(SOURCE_REFS["topology"]),
        }
        by_name.setdefault(bcm["name"], []).append(item)
    return {"raw": raw, "by_name": by_name}


def load_directory(path: Path | None) -> dict[int, dict[str, Any]]:
    if path is None:
        return {}
    directory = history.load_directory(path)
    for entry in directory.values():
        entry["source"] = dict(SOURCE_REFS["cmd_db"])
        entry["source_sha256"] = sha256_bytes(path.read_bytes())
    return directory


def directory_from_topology(topology: dict[str, Any]) -> dict[int, dict[str, Any]]:
    """Build exact address/name entries from the already-reviewed topology.

    The topology is not a second resource table: it is the archived result of
    the existing extractor and aux merge. A separately saved cmd-db directory
    may still be supplied for independent address/index/version corroboration.
    """
    result = {}
    for name, candidates in topology["by_name"].items():
        for bcm in candidates:
            address = bcm["address"]
            entry = {
                "name": name, "slave": 5, "index": None, "address": address,
                "version": None, "source": dict(bcm["source"]),
                "source_sha256": topology["raw"]["source"]["sha256"],
            }
            previous = result.get(address)
            if previous and previous["name"] != name:
                # Aliased PMIC/cmd-db addresses are not BCM topology entries;
                # refusing a ambiguous BCM mapping is safer than guessing.
                result.pop(address, None)
                result[address] = {**previous, "name": None, "aliases": [
                    previous["name"], name]}
            elif previous and previous.get("name") is None:
                previous.setdefault("aliases", []).append(name)
            else:
                result[address] = entry
    return result


def load_keyboard_addresses(path: Path) -> dict[int, str]:
    text = path.read_text()
    bases = {}
    for match in KEYBOARD_RE.finditer(text):
        bases[int(match.group(2), 16)] = f"ldoc{match.group(1)}"
    if set(bases) != {0x42E00, 0x41500}:
        raise ValueError("keyboard LDO12/LDO13 static addresses changed")
    result = {}
    for base, name in bases.items():
        result[base] = f"{name}_voltage"
        result[base + 4] = f"{name}_enable"
        result[base + 8] = f"{name}_mode"
    return result


def _source_ref(kind: str, **updates) -> dict[str, Any]:
    return {**SOURCE_REFS[kind], **updates}


def _msgid(value: int) -> tuple[dict[str, Any], list[str]]:
    reasons = []
    # The pinned writer uses length=8, WRITE bit16 and optional RESP_REQ bit8.
    # Other low-level response/control encodings are not inferred here.
    if value & ~KNOWN_MSGID_MASK:
        reasons.append("illegal_msgid")
    if not value & MSGID_WRITE:
        reasons.append("write_required")
    if (value & 0xFF) != MSGID_LENGTH:
        reasons.append("invalid_msgid_length")
    decoded = {
        "raw": value,
        "length": value & 0xFF,
        "response_requested": bool(value & history.RESP_REQ),
        "write": bool(value & (1 << 16)),
        "recognized_write_encoding": not reasons,
    }
    return decoded, reasons


def _payload(addr: int, data: int, known_bcm: bool) -> tuple[dict[str, Any], list[str]]:
    if not known_bcm:
        return {"raw": data, "bcm_vote": None}, []
    vote = {
        "commit": (data >> 30) & 1,
        "valid": (data >> 29) & 1,
        "vote_x": (data >> 14) & history.VOTE_MASK,
        "vote_y": data & history.VOTE_MASK,
        "raw": data,
    }
    reasons = []
    if data & BCM_PAYLOAD_RESERVED_MASK:
        reasons.append("reserved_payload_bits")
    if vote["valid"] != int(bool(vote["vote_x"] or vote["vote_y"])):
        reasons.append("valid_vote_mismatch")
    # A command-db BCM address is necessary but not sufficient to prove that
    # this retained word was generated by the Linux BCM voter. Non-BCM writers
    # may use the same RPMh address with a different payload encoding.
    bcm_like = not reasons
    vote["bcm_vote"] = bcm_like
    if not bcm_like:
        reasons.append("non_bcm_payload")
    return vote, reasons


def _empty_command(tcs: dict, slot: int) -> dict[str, Any]:
    return {
        "tcs": tcs["tcs"], "slot": slot, "seq": None, "nonempty": False,
        "raw": {"msgid": None, "addr": None, "data": None, "cmd_status": None},
        "read_status": {}, "resource": None, "payload": None, "msgid": None,
        "cmd_status": {"raw": None, "issued": None, "complete": None},
        "resource_evidence": "EMPTY", "evidence_level": "EMPTY",
        "current_selection_proven": False, "owner": "UNKNOWN",
        "generation": "UNKNOWN", "freshness": "UNKNOWN",
        "candidate_matches": [], "reasons": [], "sources": [],
    }


def decode_log(text: str, *, topology: dict[str, Any] | None = None,
               directory: dict[int, dict[str, Any]] | None = None,
               keyboard_addresses: dict[int, str] | None = None,
               current_evidence: list[dict[str, Any]] | None = None,
               source_path: str | None = None,
               source_sha256: str | None = None,
               early_text: str | None = None,
               early_sha256: str | None = None) -> dict[str, Any]:
    topology = topology or load_topology(DEFAULT_TOPOLOGY)
    directory = directory if directory is not None else load_directory(DEFAULT_DIRECTORY)
    if not directory:
        directory = directory_from_topology(topology)
    keyboard_addresses = keyboard_addresses or load_keyboard_addresses(
        DEFAULT_KEYBOARD_SOURCE)
    # XNU prepends a timestamp before the marker. Strip only that textual
    # prefix for JSON scanning; the strict parser remains otherwise unchanged.
    def census_text(raw: str) -> str:
        selected = []
        for line in raw.splitlines():
            marker = line.find(census_parser.MARKER)
            if marker >= 0 and line[marker + len(census_parser.MARKER):].lstrip().startswith("{"):
                selected.append(line[marker:])
        return "\n".join(selected) + "\n"

    raw_text = text
    text = census_text(text)
    rows, _ = census_parser.records_with_lines(text)
    parsed = census_parser.parse_log(text, allow_read_errors=False)
    if not parsed["success"]:
        raise ValueError("decoder requires a successful complete census")

    if early_text is not None:
        early_text = census_text(early_text)
        early_rows, _ = census_parser.records_with_lines(early_text)
        if early_rows != rows:
            raise ValueError("stream and early census views differ; refusing to merge")
        view_count = 2
        normalized_equal = True
    else:
        view_count = 1
        normalized_equal = None

    evidence_keys = set()
    for item in current_evidence or []:
        if not isinstance(item, dict) or \
                item.get("session", "").lower() != parsed["session"]:
            continue
        required = ("operation_id", "phase", "source", "locator",
                    "register", "value", "timestamp")
        if any(key not in item for key in required):
            continue
        if item["phase"] not in DIRECT_PHASES or \
                item["source"] not in ("writer-v1", "direct-phase-register") or \
                not isinstance(item["locator"], str) or not item["locator"] or \
                not isinstance(item["register"], str) or \
                type(item["value"]) is not int or \
                type(item["timestamp"]) not in (int, float):
            continue
        if isinstance(item.get("tcs"), int) and isinstance(item.get("slot"), int):
            evidence_keys.add((item["tcs"], item["slot"]))

    by_tcs: dict[int, list[dict]] = {i: [] for i in range(8)}
    for rec in rows:
        if rec["kind"] == "cmd":
            by_tcs[rec["tcs"]].append(rec)

    tcs_results = []
    all_commands = []
    for tcs_id in range(8):
        trec = next(r for r in rows if r["kind"] == "tcs" and r["tcs"] == tcs_id)
        commands = []
        for slot in range(16):
            rec = next((r for r in by_tcs[tcs_id] if r["slot"] == slot), None)
            if rec is None:
                raise ValueError(f"missing TCS{tcs_id} slot{slot}")
            cmd = _empty_command(trec, slot)
            cmd["seq"] = rec["seq"]
            cmd["read_status"] = {
                "msgid": rec["msgid_status"], "addr": rec["addr_status"],
                "data": rec["data_status"], "cmd_status": rec["cmd_status_read"],
            }
            nonempty = any(rec[k] != 0 for k in NONEMPTY_FIELDS)
            cmd["nonempty"] = nonempty
            cmd["raw"] = {k: rec[k] for k in NONEMPTY_FIELDS}
            cmd["cmd_status"] = {
                "raw": rec["cmd_status"],
                "issued": bool(rec["cmd_status"] & (1 << 8)),
                "complete": bool(rec["cmd_status"] & (1 << 16)),
                "interpretation": "status bits only; not owner/generation/cleanup/DDR proof",
            }
            if not nonempty:
                commands.append(cmd)
                all_commands.append(cmd)
                continue

            addr = rec["addr"]
            msgid, reasons = _msgid(rec["msgid"])
            cmd["msgid"] = msgid
            entry = directory.get(addr)
            topo = None
            if entry:
                candidates = topology["by_name"].get(entry["name"], [])
                # Exact address+name binding, never name-only across addresses.
                topo = next((b for b in candidates if b["address"] == addr), None)
                resource = {
                    "name": entry["name"], "slave": entry.get("slave"),
                    "index": entry.get("index"), "address": addr,
                    "version": entry.get("version"),
                    "vcd": topo["vcd"] if topo else None,
                    "unit": topo["unit"] if topo else None,
                    "width": topo["width"] if topo else None,
                    "topology_voter_indices": sorted({
                        b["voter_index"] for b in candidates
                        if b["address"] == addr}),
                    "sources": [entry["source"]],
                }
                if topo:
                    resource["sources"].append(topo["source"])
                cmd["resource"] = resource
                known_bcm = bool(topo)
                cmd["resource_evidence"] = "DECODED_STATIC" if known_bcm else "UNKNOWN"
            else:
                keyboard_resource = keyboard_addresses.get(addr)
                keyboard_name = (keyboard_resource.rsplit("_", 1)[0]
                                 if keyboard_resource else None)
                cmd["resource"] = {
                    "name": keyboard_resource, "address": addr,
                    "ldo": keyboard_name,
                    "register_kind": (keyboard_resource.rsplit("_", 1)[1]
                                      if keyboard_resource else None),
                    "slave": 4 if keyboard_resource else None, "vcd": None,
                    "sources": [dict(SOURCE_REFS["keyboard"])]
                    if keyboard_resource else [dict(SOURCE_REFS["cmd_db"])],
                }
                known_bcm = False
                if not keyboard_resource:
                    reasons.append("unmapped_addr")

            is_keyboard_addr = addr in keyboard_addresses
            payload, payload_reasons = _payload(addr, rec["data"], known_bcm)
            cmd["payload"] = payload
            reasons.extend(payload_reasons)
            if is_keyboard_addr:
                reasons.append("non_bcm_regulator_payload")
            elif entry and not topo:
                reasons.append("missing_verified_topology_aux")

            candidates = []
            if addr in keyboard_addresses:
                candidates.append({
                    "id": "keyboard_ldo12_ldo13_candidate",
                    "resource": keyboard_addresses[addr],
                    "evidence_level": "DECODED_STATIC",
                    "supported": "exact static source/cmd-db address",
                    "not_proven": "writer identity, current selection, phase and generation",
                    "source": _source_ref("keyboard"),
                })
            display_matches = [
                b for b in topology["by_name"].get(entry["name"], [])
                if b.get("voter_index") == 1 and b["address"] == addr
            ] if entry else []
            for match in display_matches:
                candidates.append({
                    "id": "display_voter1_shared_name_candidate",
                    "resource": match["name"], "voter_index": 1,
                    "evidence_level": "DECODED_STATIC",
                    "supported": "same-name display topology and exact command-db address",
                    "not_proven": "display RSC/voter1 access, ownership or current request; snapshot is apps DRV2 voter0",
                    "source": match["source"],
                })
            cmd["candidate_matches"] = candidates

            current = ((tcs_id, slot) in evidence_keys and not any(
                reason in reasons for reason in
                ("illegal_msgid", "invalid_msgid_length", "write_required",
                 "unmapped_addr", "valid_vote_mismatch",
                 "reserved_payload_bits")))
            cmd["current_selection_proven"] = current
            if current and (known_bcm or is_keyboard_addr):
                cmd["evidence_level"] = "DECODED_CURRENT"
            elif known_bcm and not any(r in reasons for r in
                                      ("illegal_msgid", "invalid_msgid_length",
                                       "write_required", "unmapped_addr",
                                       "reserved_payload_bits", "non_bcm_payload")):
                # A static BCM resource/payload mapping is not proof that this
                # retained word belongs to the current selection/generation.
                cmd["evidence_level"] = "HISTORY_OR_STALE_UNKNOWN"
            else:
                cmd["evidence_level"] = "UNKNOWN"
            cmd["reasons"] = sorted(set(reasons))
            cmd["sources"] = [
                _source_ref("msgid_status"), _source_ref("bcm_payload"),
                _source_ref("bcm_generation"),
            ] + (([entry["source"]] if entry else []) +
                 ([topo["source"]] if topo else []))
            commands.append(cmd)
            all_commands.append(cmd)

        nonempty = [c for c in commands if c["nonempty"]]
        tcs_results.append({
            "tcs": tcs_id,
            "seq_range": [trec["seq"], trec["seq"] + 16],
            "control": trec["control"], "status": trec["status"],
            "enabled": trec["enabled"], "wait_mask": trec["wait_mask"],
            "complete_mask": trec["complete_mask"],
            "cmd_status_ok_mask": trec["cmd_status_ok_mask"],
            "masks_valid": trec["masks_valid"],
            "nonempty_slots": len(nonempty),
            "decoded_commands": sum(c["resource_evidence"] == "DECODED_STATIC"
                                    for c in nonempty),
            "unknown_commands": sum(c["evidence_level"] == "UNKNOWN"
                                    for c in nonempty),
            "current_commands": sum(c["evidence_level"] == "DECODED_CURRENT"
                                    for c in nonempty),
            "commands": commands,
        })

    nonempty = [c for c in all_commands if c["nonempty"]]
    decoded = [c for c in nonempty if c["resource_evidence"] == "DECODED_STATIC"]
    unknown = [c for c in nonempty if c["evidence_level"] == "UNKNOWN"]
    keyboard = [c for c in nonempty if any(
        m["id"] == "keyboard_ldo12_ldo13_candidate" for m in c["candidate_matches"])]
    display = [c for c in nonempty if any(
        m["id"] == "display_voter1_shared_name_candidate" for m in c["candidate_matches"])]
    post_snapshot = []
    last_timestamp = None
    last_census_index = -1
    for line_index, line in enumerate(raw_text.splitlines()):
        timestamp_match = re.match(r"\[\s*(\d+(?:\.\d+)?)\]", line)
        timestamp = float(timestamp_match.group(1)) if timestamp_match else None
        compact = line.replace(" ", "")
        if "yudi-icc-census" in compact and '"seq"' in compact and \
                '"kind":"summary"' in compact:
            seq_match = re.search(r'"seq"\s*:\s*(\d+)', line)
            if seq_match and int(seq_match.group(1)) == parsed["sequence"]:
                last_timestamp = timestamp
                last_census_index = line_index
        match = re.search(r"yudi-keyboard: rpmh tcs=(\d+) addr=([0-9a-fA-F]+) "
                         r"data=(\d+) status=([0-9a-fA-F]+)", line)
        if not match:
            continue
        addr = int(match.group(2), 16)
        resource = keyboard_addresses.get(addr)
        data = int(match.group(3), 10)  # existing IOLog format is data=%u
        voltage_mv = data if resource and resource.endswith("_voltage") else None
        post_snapshot.append({
            "tcs": int(match.group(1)), "address": addr,
            "resource": resource,
            "data": data, "source_format": "decimal_u32",
            "voltage_mv": voltage_mv,
            "status": int(match.group(4), 16),
            "status_source_format": "hex_u32",
            "timestamp": timestamp,
            "after_last_census_timestamp": bool(
                line_index > last_census_index >= 0 and
                (last_timestamp is None or timestamp is None or
                 timestamp > last_timestamp)),
            "scope": ("same log but outside the 145-record census; cannot "
                      "establish earlier retained-slot ownership or generation"),
        })
    return {
        "schema": 1,
        "domain": "yudi-icc-census-decode-v1",
        "acquisition": {
            "session": parsed["session"],
            "source": source_path,
            "source_sha256": source_sha256 or sha256_bytes(text.encode()),
            "early_source_sha256": early_sha256,
            "view_count": view_count,
            "normalized_views_equal": normalized_equal,
            "record_count": len(rows),
            "seq_range": [1, parsed["sequence"]],
            "tcs_records": parsed["counts"]["tcs"],
            "cmd_records": parsed["counts"]["cmd"],
            "read_errors": parsed["read_errors"],
            "one_acquisition": True,
            "hardware_scope": ("one stage40 apps DRV2 read-only execution; "
                                "not two acquisitions when stream and early agree"),
        },
        "sources": {
            "fixed_commit": SOURCE_REVISION,
            "directory": (dict(SOURCE_REFS["cmd_db"])
                       if any(e.get("index") is not None for e in directory.values())
                       else {"status": "not_supplied; exact BCM addresses from archived topology"}),
            "topology_sha256": sha256_bytes(DEFAULT_TOPOLOGY.read_bytes()),
            "topology_archive_commit": "896d1d331e3633a1443ba07056793a9281184185",
            "keyboard_source_sha256": sha256_bytes(DEFAULT_KEYBOARD_SOURCE.read_bytes()),
            "keyboard_source_commit": "a49eff848ffef30bf1d022da63b276df76e8d7bc",
            "reused_decoder": ("scripts/analyze-yudi-rsc-history.py "
                               "@896d1d331e3633a1443ba07056793a9281184185: "
                               "load_directory and BCM constants"),
        },
        "summary": {
            "nonempty_commands": len(nonempty),
            "decoded_resources": len(decoded),
            "unknown_resources": len(unknown),
            "current_commands": sum(c["evidence_level"] == "DECODED_CURRENT"
                                    for c in nonempty),
            "static_only_commands": sum(
                c["evidence_level"] == "HISTORY_OR_STALE_UNKNOWN" for c in nonempty),
            "history_or_stale_unknown": sum(
                c["evidence_level"] == "HISTORY_OR_STALE_UNKNOWN" for c in nonempty),
            "empty_slots": 128 - len(nonempty),
            "distinct_decoded_resources": sorted({
                c["resource"]["name"] for c in decoded}),
        },
        "keyboard_candidates": {
            "command_count": len(keyboard),
            "locations": [{"tcs": c["tcs"], "slot": c["slot"],
                            "name": c["resource"]["name"]} for c in keyboard],
            "evidence_level": "DECODED_STATIC" if keyboard else "NOT_FOUND_IN_SNAPSHOT",
            "currentness": "UNKNOWN",
            "post_snapshot_same_log_writes": post_snapshot,
            "note": ("Exact LDO12/LDO13 addresses are only candidates. Their absence "
                     "does not prove no keyboard write; presence would not prove "
                     "current selection, phase, generation or cleanup. Later same-log "
                     "keyboard lines are separate post-snapshot context and are "
                     "never backdated into the earlier census."),
        },
        "display_candidates": {
            "command_count": len(display),
            "locations": [{"tcs": c["tcs"], "slot": c["slot"],
                           "name": c["resource"]["name"]} for c in display],
            "evidence_level": "DECODED_STATIC" if display else "NOT_FOUND_IN_SNAPSHOT",
            "currentness": "UNKNOWN",
            "note": ("Shared name/address geometry does not move these words to "
                     "display RSC 0xaf20000 or voter1; this snapshot is apps "
                     "DRV2 voter0 and did not visit display."),
        },
        "runtime_unknowns": {
            "owner": "UNKNOWN", "rsc_generation": "UNKNOWN",
            "freshness": "UNKNOWN", "unified_lock": "UNKNOWN",
            "cross_voter_order": "UNKNOWN", "cleanup": "UNKNOWN",
            "completion": "UNKNOWN", "floor": "UNKNOWN",
            "current_selection": "UNKNOWN", "ddr_complete": "UNKNOWN",
        },
        "eligibility": {
            "commit_eligible": False,
            "allowed": {"send": 0, "real_ddr_commit": 0, "absolute_commit": 0},
        },
        "tcs": tcs_results,
    }


def render_markdown(result: dict[str, Any]) -> str:
    a = result["acquisition"]
    s = result["summary"]
    lines = [
        "# stage40 真实 TCS 快照离线解码",
        "",
        f"- 一次采集：session `{a['session']}`；**{a['record_count']} 条记录**，"
        f"seq={a['seq_range'][0]}..{a['seq_range'][1]}，"
        f"TCS={a['tcs_records']}、CMD={a['cmd_records']}、read_errors={a['read_errors']}。",
        f"- 输入视图数={a['view_count']}；规范化记录一致={a['normalized_views_equal']}。"
        "stream 与 early 是同一采集的两个视图，不累计为两次或 290 条。",
        f"- stream SHA-256=`{a['source_sha256']}`；"
        f"early SHA-256=`{a['early_source_sha256'] or 'not supplied'}`。",
        "- R11 完整性边界：主数据区独立 CRC32=`0x21afd427` 仅与 cycle/report "
        "计算值一致；主日志头存储 CRC=0，不能声称“存储 CRC 匹配”。"
        "没有刷后 vendor_boot_b 分区回读哈希或运行时内核 digest。",
        f"- 非空命令={s['nonempty_commands']}；静态资源映射={s['decoded_resources']}；"
        f"UNKNOWN 命令={s['unknown_resources']}；DECODED_CURRENT={s['current_commands']}；"
        f"HISTORY_OR_STALE_UNKNOWN={s['history_or_stale_unknown']}。",
        "- 解码只绑定精确 ADDR/name、已保存 cmd-db 与 topology；"
        "未映射 ADDR、非法 MSGID 或不符合 BCM payload 的值保持 UNKNOWN。",
        "",
        "## TCS0–7 摘要",
        "",
        "| TCS | 非空槽 | 静态已解码 | UNKNOWN | 当前证据 | control/status/enabled/wait | masks(complete/ok/valid) |",
        "| --- | ---: | ---: | ---: | ---: | --- | --- |",
    ]
    for t in result["tcs"]:
        lines.append(
            f"| {t['tcs']} | {t['nonempty_slots']} | {t['decoded_commands']} | "
            f"{t['unknown_commands']} | {t['current_commands']} | "
            f"{t['control']:#x}/{t['status']:#x}/{t['enabled']:#x}/{t['wait_mask']:#x} | "
            f"{t['complete_mask']:#06x}/{t['cmd_status_ok_mask']:#06x}/"
            f"{t['masks_valid']} |")
    lines += [
        "",
        "## 非空命令与静态映射",
        "",
        "| TCS.slot | 资源 | VCD | COMMIT/VALID | X/Y | MSGID RESP | CMD_STATUS | 证据等级 |",
        "| --- | --- | ---: | --- | --- | ---: | --- | --- |",
    ]
    for t in result["tcs"]:
        for c in t["commands"]:
            if not c["nonempty"]:
                continue
            resource = c["resource"]["name"] or f"UNKNOWN@{c['raw']['addr']:#x}"
            payload = c["payload"] or {}
            vote = payload.get("bcm_vote") and payload
            vote_text = (f"{vote['commit']}/{vote['valid']}" if vote else "non-BCM/UNKNOWN")
            xy = (f"{vote['vote_x']}/{vote['vote_y']}" if vote else "UNKNOWN")
            vcd = c["resource"].get("vcd") if c["resource"] else None
            lines.append(
                f"| {c['tcs']}.{c['slot']} | {resource} | "
                f"{vcd if vcd is not None else 'UNKNOWN'} | {vote_text} | {xy} | "
                f"{c['msgid']['response_requested']} | {c['cmd_status']['raw']:#x} | "
                f"{c['evidence_level']} |")
    k = result["keyboard_candidates"]
    d = result["display_candidates"]
    lines += [
        "",
        "## 键盘 / display 候选",
        "",
        f"- 键盘 LDO12/LDO13：匹配命令 **{k['command_count']}**，"
        f"等级 `{k['evidence_level']}`，当前性 `{k['currentness']}`。"
        f"位置：{k['locations'] or '无'}。{k['note']}",
        f"- 同一日志中 census 之后的 keyboard RPMh 行："
        f"**{len(k['post_snapshot_same_log_writes'])}** 条；"
        "它们是采集后的独立上下文，不回写为此前 TCS0 slot 的 owner、"
        "generation 或 current selection 证据。",
        f"- display voter1 共享名/地址：匹配命令 **{d['command_count']}**，"
        f"等级 `{d['evidence_level']}`，当前性 `{d['currentness']}`。"
        f"位置：{d['locations'] or '无'}。{d['note']}",
        "",
        "## 仍未证明的事实",
        "",
        "- **owner、RSC generation、freshness、unified lock、cross-voter order、"
        "all-writers-current、unknown-writers-absence 均为 UNKNOWN。**",
        "- writer 九 phase 未插桩；control/status/enabled/wait、CMD_STATUS=0、"
        "空槽、重复读取稳定或 mask 一致，都不能证明当前选择、trigger、"
        "generation、cleanup、payload completion 或 DDR complete。",
        "- floor 未采集：floor_evidence=NOT_ATTEMPTED、floor_bound=0、"
        "floor_source_ready=0、node_count=0 不表示真实 floor 没有节点。",
        "- 不生成或提升 commit_eligible；保持 **commit_eligible=0**，"
        "**send_allowed=0、real_ddr_commit=0、absolute_commit_allowed=0**。",
        "",
        "## 来源与限制",
        "",
        f"- 固定 Linux 来源：`{result['sources']['fixed_commit']}`；"
        "BCM payload 见 `include/soc/qcom/tcs.h`，"
        "MSGID/CMD_STATUS 见 `drivers/soc/qcom/rpmh-rsc.c`，"
        "VCD/commit 生成语义见 `drivers/interconnect/qcom/bcm-voter.c`。",
        "- ADDR/name/VCD/unit/width/voter index 复用 "
        "`scripts/data/yudi-gpu-waipio-icc-topology.json` 与既有 "
        "`analyze-yudi-rsc-history.py` 的 cmd-db loader/BCM 常量；"
        "本次真实日志另以 `logs/yudi-log-7EDD8F5B/cmd-db-directory.json` "
        "逐项核对 slave/index/version。上述日志不进入 Git。",
        "- 静态拓扑只解释寄存器字可能是什么；它不是当前 XNU voter 聚合、"
        "客户端 AB/IB、owner 或代次证据。本工具不生成可发送 TCS/RPMh 命令。",
        "",
    ]
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--early-log", type=Path,
                        help="optional second view; normalized census records must match")
    parser.add_argument("--directory", type=Path, default=DEFAULT_DIRECTORY,
                        help="optional saved cmd-db directory for independent corroboration")
    parser.add_argument("--topology", type=Path, default=DEFAULT_TOPOLOGY)
    parser.add_argument("--keyboard-source", type=Path, default=DEFAULT_KEYBOARD_SOURCE)
    parser.add_argument("--current-evidence", type=Path,
                        help="optional same-session direct selection observations JSON list")
    parser.add_argument("--output-json", type=Path, required=True)
    parser.add_argument("--output-md", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        data = args.log.read_bytes()
        text = data.decode(errors="replace")
        early_text = None
        early_hash = None
        if args.early_log:
            early_data = args.early_log.read_bytes()
            early_text = early_data.decode(errors="replace")
            early_hash = sha256_bytes(early_data)
        current = None
        if args.current_evidence:
            current = json.loads(args.current_evidence.read_text())
        result = decode_log(
            text, topology=load_topology(args.topology),
            directory=load_directory(args.directory),
            keyboard_addresses=load_keyboard_addresses(args.keyboard_source),
            current_evidence=current, source_path=str(args.log),
            source_sha256=sha256_bytes(data), early_text=early_text,
            early_sha256=early_hash)
        args.output_json.parent.mkdir(parents=True, exist_ok=True)
        args.output_md.parent.mkdir(parents=True, exist_ok=True)
        args.output_json.write_text(json.dumps(result, indent=2, ensure_ascii=False) + "\n")
        args.output_md.write_text(render_markdown(result))
    except (OSError, ValueError, KeyError, TypeError, json.JSONDecodeError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print(json.dumps({
        "ok": True, "session": result["acquisition"]["session"],
        "records": result["acquisition"]["record_count"],
        "nonempty": result["summary"]["nonempty_commands"],
        "decoded": result["summary"]["decoded_resources"],
        "unknown": result["summary"]["unknown_resources"],
        "json": str(args.output_json), "markdown": str(args.output_md),
    }, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
