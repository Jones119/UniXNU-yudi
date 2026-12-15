#!/usr/bin/env python3
"""Strict offline validator for yudi-icc-writer-v1 keyboard phase records.

This validates observed writes and bounded summaries only. COMPLETE status and
cleanup never imply global RSC/DDR completion, ownership, generation or locks.
"""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import re
import sys
from typing import Any

MARKER = "yudi-icc-writer "
DOMAIN = "yudi-icc-writer-v1"
SCHEMA = 1
SESSION_RE = re.compile(
    r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-"
    r"[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$")
ZERO_SESSION = "00000000-0000-0000-0000-000000000000"
PHASES = ("wait", "msgid", "addr", "data", "enable", "trigger",
          "disable", "wait_clear", "irq_clear", "control_restore")
CLEANUP_PHASES = ("disable", "wait_clear", "irq_clear", "control_restore")
COMMON = ("kind", "schema", "domain", "session", "seq", "session_parse_rc")
FIELDS = {
    "run": COMMON + ("enabled", "writer", "operation_count"),
    "op": COMMON + ("op", "tcs", "offset", "ldo", "register_kind",
                    "address", "data", "msgid"),
    "phase": COMMON + ("op", "phase", "offset", "value", "write_kind"),
    "poll": COMMON + ("op", "first_status", "final_status", "polls",
                      "complete_seen", "issued_seen"),
    "cleanup": COMMON + ("op", "performed", "disabled", "wait_cleared",
                         "irq_cleared", "control_restored"),
    "summary": COMMON + ("op", "rc", "complete_seen", "polls",
                         "final_status", "cleanup_performed", "owner",
                         "rsc_generation", "freshness", "unified_lock",
                         "cross_voter_order"),
}
EXPECTED_OPS = (
    (0, 0x42E00, "ldoc12", "voltage", 1800),
    (1, 0x42E08, "ldoc12", "mode", 4),
    (2, 0x42E04, "ldoc12", "enable", 1),
    (3, 0x41500, "ldoc13", "voltage", 2700),
    (4, 0x41508, "ldoc13", "mode", 4),
    (5, 0x41504, "ldoc13", "enable", 1),
)
TCS0 = 0
MAX_TCS = 2
TCS_BASE = 0xD00
TCS_STRIDE = 0x2A0
CMD_STRIDE = 0x14
IRQ_CLEAR = 0x08
REG = {"wait": 0x10, "control": 0x14, "enable": 0x1C,
       "msgid": 0x30, "addr": 0x34, "data": 0x38, "status": 0x3C}
REGISTER_NAMES = {"wait": "WAIT", "msgid": "MSGID", "addr": "ADDR",
                  "data": "DATA", "enable": "ENABLE", "trigger": "CONTROL",
                  "disable": "ENABLE", "wait_clear": "WAIT",
                  "irq_clear": "IRQ_CLEAR",
                  "control_restore": "CONTROL", "poll": "CMD_STATUS"}
TRIGGER = (1 << 24) | (1 << 16)
MSGID = 8 | (1 << 8) | (1 << 16)
CMD_COMPLETE = 1 << 16
CMD_ISSUED = 1 << 8
MAX_POLLS = 5000
UNKNOWN = 0
TIMESTAMP_RE = re.compile(r"^\[\s*(\d+(?:\.\d+)?)\]")


def reg_offset(phase: str, tcs: int = TCS0) -> int:
    if phase in ("disable",):
        name = "enable"
    elif phase == "wait_clear":
        name = "wait"
    elif phase in ("control_restore", "trigger"):
        name = "control"
    elif phase == "irq_clear":
        return TCS_BASE + IRQ_CLEAR
    else:
        name = phase
    return TCS_BASE + tcs * TCS_STRIDE + REG[name]


def expected_phases(op: dict[str, Any]) -> list[tuple[str, int, int]]:
    tcs = op["tcs"]
    address, data = op["address"], op["data"]
    return [
        ("wait", reg_offset("wait", tcs), 1),
        ("msgid", reg_offset("msgid", tcs), MSGID),
        ("addr", reg_offset("addr", tcs), address),
        ("data", reg_offset("data", tcs), data),
        ("enable", reg_offset("enable", tcs), 1),
        ("trigger", reg_offset("control", tcs), TRIGGER),
        ("disable", reg_offset("disable", tcs), 0),
        ("wait_clear", reg_offset("wait_clear", tcs), 0),
        ("irq_clear", reg_offset("irq_clear", tcs), 1 << tcs),
        ("control_restore", reg_offset("control_restore", tcs), 0),
    ]


class ParseError(ValueError):
    pass


def _int(rec: dict, key: str, line: int, lo: int, hi: int) -> int:
    value = rec.get(key)
    if type(value) is not int or not lo <= value <= hi:
        raise ParseError(f"line {line}: {rec.get('kind')}.{key} invalid {value!r}")
    return value


def _eq(rec: dict, key: str, expected: Any, line: int) -> None:
    if type(expected) is int:
        _int(rec, key, line, expected, expected)
    elif rec.get(key) != expected or type(rec.get(key)) is not type(expected):
        raise ParseError(f"line {line}: {key} must be {expected!r}")


def _unique_object(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key}")
        result[key] = value
    return result


def records(text: str) -> list[tuple[dict[str, Any], int]]:
    found = []
    for number, line in enumerate(text.splitlines(), 1):
        marker = line.find(MARKER)
        if marker < 0:
            continue
        payload = line[marker + len(MARKER):]
        # A truncated prefix followed by concurrent text still contains the
        # marker and must never be silently skipped as a non-JSON line.
        try:
            rec = json.loads(payload, object_pairs_hook=_unique_object)
        except (ValueError, json.JSONDecodeError) as exc:
            raise ParseError(f"line {number}: invalid JSON: {exc}") from exc
        if not isinstance(rec, dict):
            raise ParseError(f"line {number}: record must be object")
        found.append((rec, number))
    return found


def timestamp_for_line(text: str, line_number: int) -> float | None:
    lines = text.splitlines()
    if not 1 <= line_number <= len(lines):
        return None
    match = TIMESTAMP_RE.match(lines[line_number - 1])
    if not match:
        return None
    value = float(match.group(1))
    return value if math.isfinite(value) else None


def parse_log(text: str, expect_six: bool = True, *,
              allow_partial: bool = False,
              allow_failure: bool = False) -> dict[str, Any]:
    rows = records(text)
    if not rows:
        raise ParseError("no writer-v1 records")
    session = None
    session_rc = None
    last_seq = 0
    summaries = {}
    ops = {}
    phases = {}
    cleanups = {}
    polls = {}
    run_seen = False
    closed_ops = set()
    active_op = None
    for rec, line in rows:
        kind = rec.get("kind")
        if kind not in FIELDS:
            raise ParseError(f"line {line}: unknown kind {kind!r}")
        if kind == "op":
            if active_op is not None:
                raise ParseError(f"line {line}: op{active_op} not closed before next op")
        elif kind in ("phase", "poll", "cleanup", "summary"):
            op_value = rec.get("op")
            if type(op_value) is not int or op_value not in ops:
                raise ParseError(f"line {line}: {kind} without op record")
            if op_value in closed_ops:
                raise ParseError(f"line {line}: record after op summary")
            if op_value != active_op:
                raise ParseError(f"line {line}: record outside active op{active_op}")
        missing = [k for k in FIELDS[kind] if k not in rec]
        extra = set(rec) - set(FIELDS[kind])
        if missing or extra:
            raise ParseError(f"line {line}: missing={missing} extra={sorted(extra)}")
        _eq(rec, "schema", SCHEMA, line)
        _eq(rec, "domain", DOMAIN, line)
        seq = _int(rec, "seq", line, 1, 0xFFFFFFFF)
        if seq != last_seq + 1:
            raise ParseError(f"line {line}: sequence gap/duplicate/rollback {seq}")
        last_seq = seq
        rc = _int(rec, "session_parse_rc", line, -2, 0)
        if session_rc is None:
            session_rc = rc
            if kind != "run":
                raise ParseError("first record must be run")
        elif rc != session_rc:
            raise ParseError(f"line {line}: session_parse_rc changed")
        value = rec["session"]
        if not isinstance(value, str) or not SESSION_RE.fullmatch(value):
            raise ParseError(f"line {line}: invalid session UUID")
        if session is None:
            session = value.lower()
            if session_rc != 0 and session != ZERO_SESSION:
                raise ParseError("unbound session requires explicit zero UUID")
            if session_rc == 0 and session == ZERO_SESSION:
                raise ParseError("zero UUID with successful session parse")
        elif value.lower() != session:
            raise ParseError(f"line {line}: cross-session record")

        if kind == "run":
            if run_seen:
                raise ParseError(f"line {line}: duplicate run")
            run_seen = True
            _eq(rec, "enabled", 1, line)
            _eq(rec, "writer", "keyboard-ldo12-ldo13", line)
            _eq(rec, "operation_count", 6, line)
            if session_rc != 0:
                _eq(rec, "enabled", 1, line)
        elif kind == "op":
            if len(ops) != rec.get("op"):
                raise ParseError(f"line {line}: ops must start at 0 and be ordered")
            op = _int(rec, "op", line, 0, 5)
            if op in ops:
                raise ParseError(f"duplicate op {op}")
            tcs = _int(rec, "tcs", line, TCS0, MAX_TCS)
            if ops and tcs != next(iter(ops.values()))["tcs"]:
                raise ParseError(f"op{op}: all six writes share the selected TCS")
            offset = _int(rec, "offset", line, 0, 0xFFFF)
            address = _int(rec, "address", line, 0, 0xFFFFFFFF)
            data = _int(rec, "data", line, 0, 0xFFFFFFFF)
            msgid = _int(rec, "msgid", line, 0, 0xFFFFFFFF)
            expected = EXPECTED_OPS[op]
            if (address, data) != (expected[1], expected[4]):
                raise ParseError(f"op{op}: unexpected address/data")
            if rec["ldo"] != expected[2] or rec["register_kind"] != expected[3]:
                raise ParseError(f"op{op}: LDO/register mismatch")
            if offset != reg_offset("addr", tcs) or msgid != MSGID:
                raise ParseError(f"op{op}: offset/msgid mismatch")
            ops[op] = rec
            phases[op] = []
            active_op = op
        elif kind == "phase":
            op = _int(rec, "op", line, 0, 5)
            phase = rec["phase"]
            if phase not in PHASES:
                raise ParseError(f"illegal phase {phase!r}")
            _int(rec, "offset", line, 0, 0xFFFF)
            _int(rec, "value", line, 0, 0xFFFFFFFF)
            _int(rec, "write_kind", line, 0, 1)
            phases.setdefault(op, []).append(rec)
        elif kind == "poll":
            op = _int(rec, "op", line, 0, 5)
            _int(rec, "first_status", line, 0, 0xFFFFFFFF)
            _int(rec, "final_status", line, 0, 0xFFFFFFFF)
            _int(rec, "polls", line, 1, MAX_POLLS)
            _int(rec, "complete_seen", line, 0, 1)
            _int(rec, "issued_seen", line, 0, 1)
            if op in polls:
                raise ParseError(f"duplicate poll op{op}")
            polls[op] = rec
        elif kind == "cleanup":
            op = _int(rec, "op", line, 0, 5)
            if op in cleanups:
                raise ParseError(f"duplicate cleanup op{op}")
            for key in ("performed", "disabled", "wait_cleared",
                        "irq_cleared", "control_restored"):
                _int(rec, key, line, 0, 1)
            if rec["performed"] and not all(rec[k] for k in
                                            ("disabled", "wait_cleared",
                                             "irq_cleared", "control_restored")):
                raise ParseError(f"op{op}: incomplete successful cleanup flags")
            if not rec["performed"] and any(rec[k] for k in
                                            ("disabled", "wait_cleared",
                                             "irq_cleared", "control_restored")):
                raise ParseError(f"op{op}: timeout cannot claim cleanup")
            cleanups[op] = rec
        else:
            op = _int(rec, "op", line, 0, 5)
            closed_ops.add(op)
            rc = _int(rec, "rc", line, -1, 0)
            _int(rec, "complete_seen", line, 0, 1)
            _int(rec, "polls", line, 1, MAX_POLLS)
            _int(rec, "final_status", line, 0, 0xFFFFFFFF)
            _int(rec, "cleanup_performed", line, 0, 1)
            for key in ("owner", "rsc_generation", "freshness",
                        "unified_lock", "cross_voter_order"):
                _eq(rec, key, UNKNOWN, line)
            if op in summaries:
                raise ParseError(f"duplicate summary op{op}")
            if (rc == 0) != bool(rec["complete_seen"]):
                raise ParseError(f"op{op}: rc/complete mismatch")
            if rc == 0 and not rec["cleanup_performed"]:
                raise ParseError(f"op{op}: success requires actual cleanup")
            if rc != 0 and rec["cleanup_performed"]:
                raise ParseError(f"op{op}: timeout summary claims cleanup")
            summaries[op] = rec
            active_op = None

    if active_op is not None and not allow_partial:
        raise ParseError(f"op{active_op}: missing summary")

    if not run_seen:
        raise ParseError("run required")
    if session_rc != 0:
        if any(rec["kind"] != "run" for rec, _ in rows):
            raise ParseError("unbound session cannot contain RPMh operations")
        if last_seq != 1:
            raise ParseError("unbound session must contain only run seq=1")
        if not (allow_failure or allow_partial):
            raise ParseError("unbound writer session is not a successful run")
        return {
            "ok": True, "success": False, "session": session,
            "session_parse_rc": session_rc, "sequence": last_seq,
            "operations": 0, "expected_operations": 6,
            "missing_ops": list(range(6)), "incomplete_ops": [],
            "successes": 0, "timeouts": 0, "failed_ops": list(range(6)),
            "complete_is_global_completion": False,
            "cleanup_proves_unified_lock": False, "owner": "UNKNOWN",
            "rsc_generation": "UNKNOWN", "freshness": "UNKNOWN",
            "unified_lock": "UNKNOWN", "cross_voter_order": "UNKNOWN",
            "records": len(rows),
        }
    if not ops:
        if allow_partial and last_seq == 1:
            return {
                "ok": True, "success": False, "session": session,
                "session_parse_rc": session_rc, "sequence": last_seq,
                "operations": 0, "expected_operations": 6,
                "missing_ops": list(range(6)), "incomplete_ops": [],
                "successes": 0, "timeouts": 0, "failed_ops": [],
                "complete_is_global_completion": False,
                "cleanup_proves_unified_lock": False, "owner": "UNKNOWN",
                "rsc_generation": "UNKNOWN", "freshness": "UNKNOWN",
                "unified_lock": "UNKNOWN", "cross_voter_order": "UNKNOWN",
                "records": len(rows),
            }
        raise ParseError("operations required")
    missing_ops = sorted(set(range(6)) - set(ops))
    if expect_six and missing_ops and not allow_partial:
        raise ParseError(f"expected six operations, missing {missing_ops}")
    failed_ops = list(missing_ops)
    incomplete_ops = []
    for op, rec in ops.items():
        if op not in summaries:
            if allow_partial:
                incomplete_ops.append(op)
                failed_ops.append(op)
                continue
            raise ParseError(f"op{op}: missing summary")
        if rec["seq"] >= summaries[op]["seq"]:
            raise ParseError(f"op{op}: summary must follow op")
        if op not in polls or op not in cleanups:
            raise ParseError(f"op{op}: missing poll/cleanup")
        summary, poll, cleanup = summaries[op], polls[op], cleanups[op]
        rc = summary["rc"]
        expected = expected_phases(rec)
        if rc != 0:
            expected = expected[:6]
        actual = phases.get(op, [])
        if len(actual) != len(expected):
            raise ParseError(f"op{op}: phase count/order mismatch")
        for phase_rec, (name, offset, value) in zip(actual, expected):
            if phase_rec["phase"] != name or phase_rec["offset"] != offset or \
                    phase_rec["value"] != value or phase_rec["write_kind"] != 1:
                raise ParseError(
                    f"op{op}: phase binding mismatch {phase_rec['phase']}")
            if not (rec["seq"] < phase_rec["seq"] < poll["seq"] <
                    cleanup["seq"] < summary["seq"]):
                raise ParseError(f"op{op}: record order/seq binding mismatch")
        if not actual or not (actual[-1]["seq"] < poll["seq"]):
            raise ParseError(f"op{op}: poll must follow all write phases")

        complete_bit = bool(poll["final_status"] & CMD_COMPLETE)
        issued_bit = bool(poll["final_status"] & CMD_ISSUED)
        first_complete = bool(poll["first_status"] & CMD_COMPLETE)
        first_issued = bool(poll["first_status"] & CMD_ISSUED)
        if poll["complete_seen"] != int(complete_bit or first_complete):
            raise ParseError(f"op{op}: complete_seen not provable from poll status")
        if not poll["issued_seen"] and (issued_bit or first_issued):
            raise ParseError(f"op{op}: issued_seen contradicts endpoint status")
        if poll["polls"] == 1 and poll["first_status"] != poll["final_status"]:
            raise ParseError(f"op{op}: first/final differ with one poll")
        if rc == 0:
            # A successful helper exits on the first COMPLETE read. The two
            # endpoint statuses therefore bound the poll count precisely.
            expected_polls = 1 if first_complete else None
            if not complete_bit or poll["polls"] >= MAX_POLLS or \
                    (expected_polls is not None and poll["polls"] != expected_polls) or \
                    (not first_complete and poll["polls"] < 2):
                raise ParseError(f"op{op}: invalid successful poll sequence")
        elif poll["polls"] != MAX_POLLS or complete_bit or first_complete:
            # The timeout path exhausts all 5000 reads and performs one final
            # status read only for the legacy log; writer state is that poll.
            raise ParseError(f"op{op}: timeout must exhaust all polls without COMPLETE")
        if summary["polls"] != poll["polls"] or \
                summary["final_status"] != poll["final_status"] or \
                summary["complete_seen"] != poll["complete_seen"]:
            raise ParseError(f"op{op}: summary/poll mismatch")
        expected_cleanup = 1 if rc == 0 else 0
        if cleanup["performed"] != expected_cleanup or \
                summary["cleanup_performed"] != expected_cleanup:
            raise ParseError(f"op{op}: cleanup/rc mismatch")
        for key in ("disabled", "wait_cleared", "irq_cleared",
                    "control_restored"):
            if cleanup[key] != expected_cleanup:
                raise ParseError(f"op{op}: cleanup {key} inconsistent")
        if rc == 0:
            if not complete_bit or not summary["complete_seen"]:
                raise ParseError(f"op{op}: success lacks complete bit")
        else:
            if complete_bit or summary["complete_seen"]:
                raise ParseError(f"op{op}: failure with complete bit")
            failed_ops.append(op)

    if len(polls) != len(ops) or len(cleanups) != len(ops) or \
            len(summaries) != len(ops):
        raise ParseError("orphan poll/cleanup/summary records")
    successes = sum(r["rc"] == 0 for r in summaries.values())
    timeouts = sum(r["rc"] != 0 for r in summaries.values())
    complete_profile = (len(ops) == 6 and set(ops) == set(range(6)) and
                        len(summaries) == 6 and len(polls) == 6 and
                        len(cleanups) == 6 and not incomplete_ops and
                        all(len(phases.get(op, [])) ==
                            (10 if summaries[op]["rc"] == 0 else 6)
                            for op in ops) and last_seq == 85)
    success = bool(complete_profile and successes == 6 and timeouts == 0)
    if not success and not (allow_failure or allow_partial):
        raise ParseError(f"writer run not successful: successes={successes} "
                         f"timeouts={timeouts} failed_ops={failed_ops} "
                         f"incomplete_ops={incomplete_ops}")
    expected_seq = 1 + sum(1 + len(phases.get(op, [])) + 3 for op in ops)
    if last_seq != expected_seq and not allow_partial:
        raise ParseError("record count/seq does not match bounded op profile")
    if incomplete_ops:
        raise ParseError(f"partial option cannot hide started incomplete ops "
                         f"{incomplete_ops}; truncation is rejected")

    return {
        "ok": True, "success": success,
        "session": session, "session_parse_rc": session_rc,
        "sequence": last_seq, "operations": len(ops),
        "expected_operations": 6, "missing_ops": missing_ops,
        "incomplete_ops": incomplete_ops,
        "successes": successes, "timeouts": timeouts,
        "failed_ops": sorted(set(failed_ops)),
        "complete_is_global_completion": False,
        "cleanup_proves_unified_lock": False,
        "owner": "UNKNOWN", "rsc_generation": "UNKNOWN",
        "freshness": "UNKNOWN", "unified_lock": "UNKNOWN",
        "cross_voter_order": "UNKNOWN",
        "records": len(rows),
    }


def current_evidence(text: str) -> list[dict[str, Any]]:
    """Return timestamped op-bound observations from one complete valid run.

    Corrupt, incomplete, unbound or failed writer logs return no evidence. The
    returned seq lets the census decoder compare every provenance field with
    the original record instead of trusting a caller-supplied tcs/slot pair.
    """
    try:
        result = parse_log(text)
    except (OSError, ParseError, KeyError, TypeError, ValueError):
        return []
    if not result["success"]:
        return []
    rows = records(text)
    ops = {rec["op"]: rec for rec, _ in rows if rec.get("kind") == "op"}
    evidence = []
    for rec, line in rows:
        kind = rec["kind"]
        if kind not in ("phase", "poll"):
            continue
        op = rec["op"]
        op_rec = ops[op]
        tcs = op_rec["tcs"]
        if kind == "phase":
            phase = rec["phase"]
            offset = rec["offset"]
            value = rec["value"]
        else:
            phase = "poll"
            offset = reg_offset("status", tcs)
            value = rec["final_status"]
        evidence.append({
            "session": result["session"],
            "tcs": tcs,
            "slot": 0,  # rpmhRegulatorWrite() always uses command slot 0.
            "operation_id": op,
            "phase": phase,
            "source": "writer-v1",
            "locator": f"op{op}/{phase}",
            "register": REGISTER_NAMES[phase],
            "offset": offset,
            "value": value,
            "timestamp": timestamp_for_line(text, line),
            "seq": rec["seq"],
            "address": op_rec["address"],
            "data": op_rec["data"],
            "msgid": op_rec["msgid"],
        })
    return evidence


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("log", type=Path)
    parser.add_argument("--allow-partial", action="store_true",
                        help="permit truncated op sets for failure inspection")
    parser.add_argument("--allow-failure", action="store_true",
                        help="return rc=0 for structurally valid failed runs; success stays false")
    args = parser.parse_args(argv)
    try:
        result = parse_log(args.log.read_text(errors="replace"),
                           expect_six=not args.allow_partial,
                           allow_partial=args.allow_partial,
                           allow_failure=args.allow_failure)
    except (OSError, ParseError, KeyError, TypeError, ValueError) as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
