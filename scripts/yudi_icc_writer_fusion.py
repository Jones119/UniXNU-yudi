#!/usr/bin/env python3
"""Fuse keyboard writer-v1 observations with an earlier census snapshot.

The two evidence objects remain separate:

* keyboard operations are OBSERVED only for phases present in writer-v1;
* old census commands never inherit later writes, cleanup, ownership or
  generation.  A command can be marked current only by an independently
  supplied, directly observed selection that matches the census command word
  and falls inside the census read window.

This tool is offline and never accesses a device or sends RPMh/DDR commands.
"""
from __future__ import annotations

import argparse
from collections import Counter
import copy
import hashlib
import importlib.util
import json
import math
from pathlib import Path
import re
import sys
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / "scripts"
TIMESTAMP_RE = re.compile(r"^\[\s*(\d+(?:\.\d+)?)\]")


def _load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


decoder = _load("yudi_census_decode_for_fusion",
                SCRIPTS / "yudi_icc_census_decode.py")
census_parser = decoder.census_parser
writer_parser = decoder.writer_parser

PHASE_LABELS = {
    "wait": "WAIT", "msgid": "MSGID", "addr": "ADDR", "data": "DATA",
    "enable": "ENABLE", "trigger": "TRIGGER", "disable": "DISABLE",
    "wait_clear": "WAIT_CLEAR", "irq_clear": "IRQ_CLEAR",
    "control_restore": "CONTROL_RESTORE",
}
UNKNOWN = "UNKNOWN"


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode(errors="replace")).hexdigest()


def timestamp_at(text: str, line_number: int) -> float | None:
    lines = text.splitlines()
    if not 1 <= line_number <= len(lines):
        return None
    match = TIMESTAMP_RE.match(lines[line_number - 1])
    if not match:
        return None
    value = float(match.group(1))
    return value if math.isfinite(value) else None


def _census_timestamps(text: str) -> dict[int, float | None]:
    result = {}
    for line in text.splitlines():
        marker = line.find(census_parser.MARKER)
        if marker < 0:
            continue
        try:
            rec = json.loads(line[marker + len(census_parser.MARKER):])
        except (ValueError, json.JSONDecodeError):
            continue
        if not isinstance(rec, dict) or type(rec.get("seq")) is not int:
            continue
        match = TIMESTAMP_RE.match(line)
        result[rec["seq"]] = float(match.group(1)) if match else None
    return result


def _census_summary_timestamp(text: str) -> float | None:
    rows, line_numbers = census_parser.records_with_lines(text)
    for rec, line_number in zip(rows, line_numbers):
        if rec.get("kind") == "summary":
            # records_with_lines gives physical source line numbers.
            return timestamp_at(text, line_number)
    return None


def _early_matches(stream_text: str, early_text: str | None) -> bool | None:
    if early_text is None:
        return None
    stream_rows, _ = census_parser.records_with_lines(stream_text)
    early_rows, _ = census_parser.records_with_lines(early_text)
    if stream_rows != early_rows:
        raise ValueError("stream and early census records differ")
    return True


def _writer_keyboard(text: str, parse_result: dict[str, Any],
                     census_summary_timestamp: float | None) -> dict[str, Any]:
    rows = writer_parser.records(text)
    by_op = {op: [] for op in range(6)}
    for rec, line in rows:
        if rec.get("op") in by_op and rec.get("kind") != "op":
            by_op[rec["op"]].append((rec, line))

    operations = []
    for op_id in range(6):
        op_rec = next(r for r, _ in rows
                      if r.get("kind") == "op" and r.get("op") == op_id)
        op_line = next(n for r, n in rows if r is op_rec)
        op_rows = by_op[op_id]
        phases = {}
        for rec, line in op_rows:
            if rec["kind"] == "phase":
                phases[rec["phase"]] = {
                    "seq": rec["seq"], "offset": rec["offset"],
                    "value": rec["value"], "write_kind": rec["write_kind"],
                    "timestamp": timestamp_at(text, line),
                }
        poll_rec, poll_line = next((r, n) for r, n in op_rows
                                   if r["kind"] == "poll")
        cleanup_rec, cleanup_line = next((r, n) for r, n in op_rows
                                         if r["kind"] == "cleanup")
        summary_rec, summary_line = next((r, n) for r, n in op_rows
                                         if r["kind"] == "summary")
        phase_status = {label: ("OBSERVED" if name in phases else "MISSING")
                        for name, label in PHASE_LABELS.items()}
        phase_status["POLL"] = "OBSERVED"
        phase_status["CLEANUP"] = "OBSERVED"
        phase_status["SELECTION"] = UNKNOWN
        phase_records = {label: phases[name] for name, label in PHASE_LABELS.items()
                         if name in phases}
        op_timestamp = timestamp_at(text, op_line)
        summary_timestamp = timestamp_at(text, summary_line)
        after_census = None
        if census_summary_timestamp is not None and op_timestamp is not None:
            after_census = op_timestamp > census_summary_timestamp
        operations.append({
            "op": op_id,
            "ldo": op_rec["ldo"],
            "register_kind": op_rec["register_kind"],
            "address": op_rec["address"],
            "data": op_rec["data"],
            "tcs": op_rec["tcs"],
            "slot": 0,
            "msgid": op_rec["msgid"],
            "writer_seq": {
                "op": op_rec["seq"],
                "phases": [phases[name]["seq"] for name in PHASE_LABELS
                           if name in phases],
                "poll": poll_rec["seq"],
                "cleanup": cleanup_rec["seq"],
                "summary": summary_rec["seq"],
                "first": op_rec["seq"], "last": summary_rec["seq"],
            },
            "timestamps": {
                "op": op_timestamp, "summary": summary_timestamp,
                "poll": timestamp_at(text, poll_line),
                "cleanup": timestamp_at(text, cleanup_line),
            },
            "after_census_summary": after_census,
            "phase_status": phase_status,
            "phase_records": phase_records,
            "poll": {
                "seq": poll_rec["seq"],
                "first_status": poll_rec["first_status"],
                "final_status": poll_rec["final_status"],
                "polls": poll_rec["polls"],
                "complete_seen": poll_rec["complete_seen"],
                "issued_seen": poll_rec["issued_seen"],
            },
            "cleanup": {
                "seq": cleanup_rec["seq"],
                "performed": cleanup_rec["performed"],
                "disabled": cleanup_rec["disabled"],
                "wait_cleared": cleanup_rec["wait_cleared"],
                "irq_cleared": cleanup_rec["irq_cleared"],
                "control_restored": cleanup_rec["control_restored"],
            },
            "summary": {
                "seq": summary_rec["seq"], "rc": summary_rec["rc"],
                "complete_seen": summary_rec["complete_seen"],
                "polls": summary_rec["polls"],
                "final_status": summary_rec["final_status"],
                "cleanup_performed": summary_rec["cleanup_performed"],
            },
            "local_operation_success": bool(
                summary_rec["rc"] == 0 and summary_rec["complete_seen"] == 1 and
                summary_rec["cleanup_performed"] == 1 and
                len(phases) == 10),
            "local_scope_only": True,
            "selection": UNKNOWN,
            "owner": UNKNOWN,
            "rsc_generation": UNKNOWN,
            "freshness": UNKNOWN,
            "unified_lock": UNKNOWN,
            "cross_voter_order": UNKNOWN,
            "all_writers_current": UNKNOWN,
        })

    run_rec, run_line = next((r, n) for r, n in rows if r["kind"] == "run")
    return {
        "writer_id": "keyboard",
        "writer": "keyboard-ldo12-ldo13",
        "session": parse_result["session"],
        "session_parse_rc": parse_result["session_parse_rc"],
        "writer_seq": {
            "run": run_rec["seq"], "first": 1,
            "last": parse_result["sequence"], "count": parse_result["records"],
        },
        "run_timestamp": timestamp_at(text, run_line),
        "success": parse_result["success"],
        "successes": parse_result["successes"],
        "timeouts": parse_result["timeouts"],
        "operations": operations,
        "selection": UNKNOWN,
        "owner": UNKNOWN,
        "rsc_generation": UNKNOWN,
        "freshness": UNKNOWN,
        "unified_lock": UNKNOWN,
        "cross_voter_order": UNKNOWN,
        "all_writers_current": UNKNOWN,
        "all_system_writers_complete": False,
        "global_rsc_or_ddr_completion": False,
        "completion_scope": ("six local driver operations with direct "
                             "phase/poll/cleanup records only"),
    }


def _selection_audit_item(item: dict[str, Any]) -> dict[str, Any]:
    keys = ("seq", "session", "operation_id", "tcs", "slot", "phase",
            "source", "locator", "register", "offset", "value", "timestamp",
            "address", "data", "msgid")
    return {key: item.get(key) for key in keys if key in item}


def _evaluate_selection(item: Any, *, duplicate_seq: bool, session: str,
                        commands: dict[tuple[int, int], dict[str, Any]],
                        census_timestamps: dict[int, float | None],
                        first_census_timestamp: float | None) -> str | None:
    if not isinstance(item, dict):
        return "selection_not_object"
    if duplicate_seq:
        return "duplicate_selection_seq"
    selection_session = item.get("session")
    if not isinstance(selection_session, str) or \
            not writer_parser.SESSION_RE.fullmatch(selection_session):
        return "selection_session_invalid"
    selection_session = selection_session.lower()
    if selection_session == writer_parser.ZERO_SESSION:
        return "selection_session_unbound"
    if selection_session != session:
        return "selection_session_mismatch"
    seq = item.get("seq")
    if type(seq) is not int or seq <= 0:
        return "selection_seq_invalid"
    required = ("operation_id", "tcs", "slot", "phase", "source", "locator",
                "register", "offset", "value", "timestamp", "address",
                "data", "msgid")
    if any(key not in item for key in required):
        return "selection_missing_provenance"
    op_id = item["operation_id"]
    if type(op_id) is not int or not 0 <= op_id < 6:
        return "selection_op_invalid"
    tcs_id, slot = item["tcs"], item["slot"]
    if type(tcs_id) is not int or type(slot) is not int:
        return "selection_tcs_slot_invalid"
    command = commands.get((tcs_id, slot))
    if command is None or not command["nonempty"]:
        return "census_command_word_mismatch"
    if item["phase"] != "selection" or \
            item["source"] != "direct-phase-register" or \
            item["locator"] != f"op{op_id}/selection" or \
            item["register"] != "WAIT":
        return "selection_phase_provenance_invalid"
    timestamp = item["timestamp"]
    if type(timestamp) not in (int, float) or not math.isfinite(timestamp) or \
            timestamp < 0:
        return "selection_timestamp_invalid"

    expected = writer_parser.EXPECTED_OPS[op_id]
    address, data = expected[1], expected[4]
    if item["address"] != address or item["data"] != data or \
            item["msgid"] != writer_parser.MSGID:
        return "selection_op_address_data_mismatch"
    if command["address"] != address or command["data"] != data or \
            command["msgid"] != writer_parser.MSGID:
        return "census_command_word_mismatch"
    expected_offset = writer_parser.reg_offset("wait", tcs_id)
    if item["offset"] != expected_offset or item["value"] != 1:
        return "selection_register_value_mismatch"

    command_timestamp = census_timestamps.get(command["census_seq"])
    if command_timestamp is None or first_census_timestamp is None:
        return "census_timestamp_unavailable"
    if timestamp < first_census_timestamp or timestamp > command_timestamp:
        return "selection_outside_census_window"
    return None


def fuse(*, census_text: str, writer_text: str,
         decoded: dict[str, Any] | None = None,
         selection_evidence: list[dict[str, Any]] | None = None,
         early_text: str | None = None,
         writer_parse_snapshot: dict[str, Any] | None = None,
         input_hashes: dict[str, Any] | None = None) -> dict[str, Any]:
    census_result = census_parser.parse_log(census_text, allow_read_errors=False)
    if not census_result["success"]:
        raise ValueError("fusion requires a successful complete census")
    writer_result = writer_parser.parse_log(writer_text)
    if not writer_result["success"]:
        raise ValueError("fusion requires six complete successful writer ops")
    session = census_result["session"]
    if session != writer_result["session"]:
        raise ValueError("census/writer session mismatch")
    if writer_parse_snapshot is not None:
        for key in ("session", "records", "sequence", "operations",
                    "successes", "timeouts", "success", "ok"):
            if writer_parse_snapshot.get(key) != writer_result.get(key):
                raise ValueError(f"writer parse snapshot mismatch: {key}")
    early_match = _early_matches(census_text, early_text)

    # Always recompute command words and evidence levels from the raw census.
    # A supplied decoded JSON is an audit snapshot, never an authority to mark
    # commands current in the new fusion view.
    recomputed = decoder.decode_log(census_text)
    writer_recomputed = decoder.decode_log(census_text, writer_text=writer_text)
    if decoded is not None:
        decoded = copy.deepcopy(decoded)
        if decoded.get("acquisition", {}).get("session") != session:
            raise ValueError("decoded census session mismatch")
        old_summary = decoded.get("summary", {})
        new_summary = recomputed.get("summary", {})
        for key in ("nonempty_commands", "decoded_resources"):
            if old_summary.get(key) != new_summary.get(key):
                raise ValueError(f"decoded census summary mismatch: {key}")
        old_audit = decoded.get("current_evidence", {})
        new_audit = writer_recomputed.get("current_evidence", {})
        if old_audit.get("writer_records") == 66:
            for key in ("accepted", "rejected"):
                if old_audit.get(key) != new_audit.get(key):
                    raise ValueError(f"decoded writer audit mismatch: {key}")
            audit_source = decoded
        else:
            # A synthetic/non-writer decode has no R15 audit to preserve.
            audit_source = writer_recomputed
    else:
        audit_source = writer_recomputed
    # All command views and derived counts come from the raw census, not from
    # the supplied JSON's current/evidence-level claims.
    decoded = recomputed

    summary_timestamp = _census_summary_timestamp(census_text)
    keyboard = _writer_keyboard(writer_text, writer_result, summary_timestamp)
    evidence = writer_parser.current_evidence(writer_text)
    if len(evidence) != 66:
        raise ValueError("expected 60 writer phases and six poll observations")

    original_audit = audit_source.get("current_evidence", {})
    accepted_original = copy.deepcopy(original_audit.get("accepted", []))
    rejected_original = copy.deepcopy(original_audit.get("rejected", []))
    disposition = {}
    for item in accepted_original:
        if type(item.get("seq")) is int:
            disposition[item["seq"]] = ("accepted", None)
    for item in rejected_original:
        if type(item.get("seq")) is int:
            disposition[item["seq"]] = ("rejected", item.get("reason"))
    reasons = Counter(item.get("reason", "UNKNOWN") for item in rejected_original)

    writer_observations = []
    for item in evidence:
        state, original_reason = disposition.get(
            item["seq"], ("NOT_EVALUATED", None))
        writer_observations.append({
            "writer_seq": item["seq"], "operation_id": item["operation_id"],
            "phase": item["phase"], "tcs": item["tcs"], "slot": item["slot"],
            "register": item["register"], "offset": item["offset"],
            "value": item["value"], "timestamp": item["timestamp"],
            "address": item["address"], "data": item["data"],
            "msgid": item["msgid"], "locator": item["locator"],
            "decoder_disposition": state,
            "original_reason": original_reason,
            "backdated_to_census": False,
        })

    commands = {}
    command_list = []
    for tcs in decoded["tcs"]:
        for raw in tcs["commands"]:
            command = {
                "tcs": raw["tcs"], "slot": raw["slot"],
                "census_seq": raw["seq"], "nonempty": raw["nonempty"],
                "msgid": raw["raw"]["msgid"], "address": raw["raw"]["addr"],
                "data": raw["raw"]["data"],
                "cmd_status": raw["raw"]["cmd_status"],
                "resource_name": (raw.get("resource") or {}).get("name"),
                "evidence_level": raw["evidence_level"],
                "current_selection_proven": False,
                "owner": UNKNOWN, "writer_id": UNKNOWN,
                "generation": UNKNOWN, "rsc_generation": UNKNOWN,
                "freshness": UNKNOWN, "cleanup": UNKNOWN,
                "selection_source": None,
            }
            commands[(command["tcs"], command["slot"])] = command
            command_list.append(command)

    census_timestamps = _census_timestamps(census_text)
    timestamped = [value for value in census_timestamps.values()
                   if value is not None]
    first_census_timestamp = min(timestamped) if timestamped else None
    selection_items = list(selection_evidence or [])
    selection_counts = Counter(item.get("seq") for item in selection_items
                               if isinstance(item, dict))
    selection_accepted = []
    selection_rejected = []
    for item in selection_items:
        duplicate = bool(isinstance(item, dict) and
                         selection_counts.get(item.get("seq"), 0) > 1)
        reason = _evaluate_selection(
            item, duplicate_seq=duplicate, session=session, commands=commands,
            census_timestamps=census_timestamps,
            first_census_timestamp=first_census_timestamp)
        audit = _selection_audit_item(item) if isinstance(item, dict) else {
            "value": repr(item)}
        if reason:
            selection_rejected.append({**audit, "reason": reason})
            continue
        if isinstance(audit.get("session"), str):
            audit["session"] = audit["session"].lower()
        selection_accepted.append({**audit, "reason": None})
        command = commands[(item["tcs"], item["slot"])]
        command["current_selection_proven"] = True
        command["evidence_level"] = "DECODED_CURRENT"
        command["writer_id"] = "keyboard"
        command["selection_source"] = {
            "seq": item["seq"], "source": item["source"],
            "locator": item["locator"], "timestamp": item["timestamp"],
        }
        # Deliberately leave cleanup/owner/generation UNKNOWN. A later
        # cleanup summary cannot be moved backwards into this old command.

    expected_pairs = {(address, data) for _, address, _, _, data in
                      writer_parser.EXPECTED_OPS}
    expected_addresses = {address for _, address, _, _, _ in
                          writer_parser.EXPECTED_OPS}
    nonempty_commands = [c for c in command_list if c["nonempty"]]
    pair_occurrences = sum((c["address"], c["data"]) in expected_pairs
                           for c in nonempty_commands)
    address_occurrences = sum(c["address"] in expected_addresses
                              for c in nonempty_commands)
    current_commands = sum(c["current_selection_proven"] for c in command_list)
    summary = decoded["summary"]
    safety = {
        "all_system_writers_complete": False,
        "unknown_writers": UNKNOWN,
        "all_writers_current": UNKNOWN,
        "floor_evidence": "NOT_ATTEMPTED",
        "floor_bound": 0,
        "floor_source_ready": 0,
        "commit_eligible": False,
        "allowed": {"send": 0, "real_ddr_commit": 0, "absolute_commit": 0},
        "display_voter1": "NOT_RUNTIME_OBSERVED_BY_KEYBOARD_FUSION",
        "future_ddr_commit": "NOT_RUNTIME_OBSERVED_BY_KEYBOARD_FUSION",
        "gpu_diagnostic": "NOT_RUNTIME_OBSERVED_BY_KEYBOARD_FUSION",
        "global_rsc_or_ddr_completion": False,
        "ddr_complete": UNKNOWN,
    }
    inputs = {
        "census_sha256": sha256_text(census_text),
        "writer_sha256": sha256_text(writer_text),
        "decoded_sha256": None,
        "early_sha256": None,
        "census_records": census_result["sequence"],
        "writer_records": writer_result["records"],
        "early_records": (census_result["sequence"] if early_match else None),
        "early_matches_stream": early_match,
    }
    for key, value in (input_hashes or {}).items():
        if key in inputs and inputs[key] is not None and inputs[key] != value:
            raise ValueError(f"input hash/metadata conflict for {key}: "
                             f"computed={inputs[key]!r}, supplied={value!r}")
        inputs[key] = value
    return {
        "schema": "yudi-icc-writer-fusion-v1",
        "domain": "offline-keyboard-writer-census-fusion",
        "inputs": inputs,
        "keyboard": keyboard,
        "census": {
            "session": session,
            "record_count": census_result["sequence"],
            "seq_range": [1, census_result["sequence"]],
            "tcs_count": census_result["counts"]["tcs"],
            "cmd_count": census_result["counts"]["cmd"],
            "nonempty_count": summary["nonempty_commands"],
            "decoded_resources": summary["decoded_resources"],
            "unknown_resources": summary["unknown_resources"],
            "history_or_stale_unknown": summary["history_or_stale_unknown"],
            "current_commands": current_commands,
            "census_summary_timestamp": summary_timestamp,
            "keyboard_addr_data_occurrences": pair_occurrences,
            "keyboard_address_occurrences": address_occurrences,
            "decoder_audit": {
                "writer_records": original_audit.get("writer_records"),
                "accepted_count": len(accepted_original),
                "rejected_count": len(rejected_original),
                "accepted": accepted_original,
                "rejected": rejected_original,
                "rejection_reasons": dict(sorted(reasons.items())),
                "conclusion_unchanged": True,
            },
            "writer_observations": writer_observations,
            "selection_status": ("NOT_PROVIDED" if not selection_items
                                 else "EVALUATED"),
            "selection_accepted": selection_accepted,
            "selection_rejected": selection_rejected,
            "commands": command_list,
            "runtime_unknowns": copy.deepcopy(decoded.get("runtime_unknowns", {})),
        },
        "safety": safety,
        "interpretation": {
            "keyboard_observed_scope": ("six later driver-local operations; not "
                                        "proof of earlier census selection"),
            "census_current_rule": ("independent direct selection + same "
                                    "session/TCS/slot/CMD ADDR/MSGID/DATA + "
                                    "census read window required"),
            "later_writer_cannot_backdate": True,
            "cleanup_never_inherited_by_old_census_commands": True,
            "owner_generation_freshness_lock_remain_unknown": True,
        },
    }


def fuse_paths(*, census_path: Path, writer_path: Path,
               decoded_path: Path | None = None,
               early_path: Path | None = None,
               writer_parse_path: Path | None = None,
               decode_report_path: Path | None = None,
               selection_path: Path | None = None) -> dict[str, Any]:
    census_bytes = census_path.read_bytes()
    writer_bytes = writer_path.read_bytes()
    census_text = census_bytes.decode(errors="replace")
    writer_text = writer_bytes.decode(errors="replace")
    decoded = None
    decoded_bytes = None
    if decoded_path:
        decoded_bytes = decoded_path.read_bytes()
        decoded = json.loads(decoded_bytes)
        source_hash = decoded.get("acquisition", {}).get("source_sha256")
        if source_hash and source_hash != hashlib.sha256(census_bytes).hexdigest():
            raise ValueError("decoded census source SHA-256 does not match census log")
    early_text = None
    early_bytes = None
    if early_path:
        early_bytes = early_path.read_bytes()
        early_text = early_bytes.decode(errors="replace")
        if decoded is not None:
            early_hash = decoded.get("acquisition", {}).get("early_source_sha256")
            if early_hash and early_hash != hashlib.sha256(early_bytes).hexdigest():
                raise ValueError("decoded early SHA-256 does not match early log")
    writer_parse = None
    writer_parse_bytes = None
    if writer_parse_path:
        writer_parse_bytes = writer_parse_path.read_bytes()
        writer_parse = json.loads(writer_parse_bytes)
    decode_report_bytes = None
    if decode_report_path:
        decode_report_bytes = decode_report_path.read_bytes()
    selection = None
    if selection_path:
        selection = json.loads(selection_path.read_text())
        if not isinstance(selection, list):
            raise ValueError("selection evidence must be a JSON list")
    return fuse(
        census_text=census_text, writer_text=writer_text, decoded=decoded,
        selection_evidence=selection, early_text=early_text,
        writer_parse_snapshot=writer_parse,
        input_hashes={
            "census_sha256": hashlib.sha256(census_bytes).hexdigest(),
            "writer_sha256": hashlib.sha256(writer_bytes).hexdigest(),
            "decoded_sha256": (hashlib.sha256(decoded_bytes).hexdigest()
                               if decoded_bytes else None),
            "early_sha256": (hashlib.sha256(early_bytes).hexdigest()
                             if early_bytes else None),
            "writer_parse_sha256": (hashlib.sha256(writer_parse_bytes).hexdigest()
                                     if writer_parse_bytes else None),
            "decode_report_sha256": (hashlib.sha256(decode_report_bytes).hexdigest()
                                      if decode_report_bytes else None),
        })


def render_markdown(result: dict[str, Any]) -> str:
    kb = result["keyboard"]
    census = result["census"]
    audit = census["decoder_audit"]
    lines = [
        "# Writer / census 离线证据融合",
        "",
        f"- session：`{kb['session']}`；keyboard writer seq="
        f"{kb['writer_seq']['first']}..{kb['writer_seq']['last']} "
        f"({kb['writer_seq']['count']} 条)，六 op 本地成功={kb['success']}。",
        f"- census：{census['record_count']} 条、"
        f"{census['tcs_count']} TCS、{census['cmd_count']} CMD；"
        f"非空旧命令 {census['nonempty_count']}，"
        f"HISTORY_OR_STALE_UNKNOWN={census['history_or_stale_unknown']}。",
        f"- decoder 原审计：accepted={audit['accepted_count']}、"
        f"rejected={audit['rejected_count']}、"
        f"current={census['current_commands']}；"
        f"rejection reasons=`{json.dumps(audit['rejection_reasons'], sort_keys=True)}`。",
        f"- 键盘 ADDR/DATA 在 census 非空 CMD 中出现 "
        f"{census['keyboard_addr_data_occurrences']} 次；"
        "后续六 op 不回推旧命令的 current、cleanup、owner 或 generation。",
        "",
        "## Keyboard 本地操作",
        "",
        "| op | LDO/register | ADDR | DATA | TCS | polls/status | rc/cleanup | summary seq | 晚于 census summary |",
        "| ---: | --- | ---: | ---: | ---: | --- | --- | ---: | --- |",
    ]
    for op in kb["operations"]:
        lines.append(
            f"| {op['op']} | {op['ldo']}/{op['register_kind']} | "
            f"`{op['address']:#x}` | {op['data']} | {op['tcs']} | "
            f"{op['poll']['polls']}/`{op['poll']['final_status']:#010x}` | "
            f"{op['summary']['rc']}/{op['cleanup']['performed']} | "
            f"{op['writer_seq']['summary']} | {op['after_census_summary']} |")
    lines += [
        "",
        "每个成功 op 的 WAIT、MSGID、ADDR、DATA、ENABLE、TRIGGER、DISABLE、"
        "WAIT_CLEAR、IRQ_CLEAR、CONTROL_RESTORE、POLL、CLEANUP 均为 OBSERVED；"
        "SELECTION、owner、RSC generation、freshness、unified lock、"
        "cross-voter order、all-writers-current 仍为 UNKNOWN。"
        "本地 COMPLETE/cleanup 不是全局 RSC/DDR completion。",
        "",
        "## Census current 门",
        "",
        f"- selection 状态：`{census['selection_status']}`；"
        f"accepted={len(census['selection_accepted'])}、"
        f"rejected={len(census['selection_rejected'])}。",
        "- 只有同 session、同 TCS/slot、CMD ADDR/MSGID/DATA 完全匹配、"
        "直接 selection provenance 有效且时间位于 census 读取窗口内，"
        "才允许考虑 current。后续 writer 记录只保留为 rejected/audit，"
        "不会自动提升任何旧命令。",
        "- all_system_writers_complete=false、unknown_writers=UNKNOWN、"
        "floor=NOT_ATTEMPTED、commit_eligible=0；"
        "send/real_ddr_commit/absolute_commit 均为 0。",
        "",
    ]
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--census-log", type=Path, required=True)
    parser.add_argument("--writer-log", type=Path, required=True)
    parser.add_argument("--decoded-tcs", type=Path)
    parser.add_argument("--early-log", type=Path)
    parser.add_argument("--writer-parse", type=Path,
                        help="optional delivered writer-parse-stream.json summary")
    parser.add_argument("--decode-report", type=Path,
                        help="optional delivered decode-report.md hash input")
    parser.add_argument("--selection-evidence", type=Path,
                        help="optional independent direct selection observations JSON list")
    parser.add_argument("--output-json", type=Path, required=True)
    parser.add_argument("--output-md", type=Path, required=True)
    args = parser.parse_args(argv)
    try:
        result = fuse_paths(
            census_path=args.census_log, writer_path=args.writer_log,
            decoded_path=args.decoded_tcs, early_path=args.early_log,
            writer_parse_path=args.writer_parse,
            decode_report_path=args.decode_report,
            selection_path=args.selection_evidence)
        args.output_json.parent.mkdir(parents=True, exist_ok=True)
        args.output_md.parent.mkdir(parents=True, exist_ok=True)
        args.output_json.write_text(
            json.dumps(result, indent=2, sort_keys=True, ensure_ascii=False) + "\n")
        args.output_md.write_text(render_markdown(result))
    except (OSError, ValueError, KeyError, TypeError, json.JSONDecodeError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    census = result["census"]
    print(json.dumps({
        "ok": True, "session": census["session"],
        "keyboard_ops": len(result["keyboard"]["operations"]),
        "census_records": census["record_count"],
        "accepted": census["decoder_audit"]["accepted_count"],
        "rejected": census["decoder_audit"]["rejected_count"],
        "current": census["current_commands"],
        "json": str(args.output_json), "markdown": str(args.output_md),
    }, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
