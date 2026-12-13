#!/usr/bin/env python3
"""Validate and normalize stage30 yudi-icc-sampler-v1 JSONL records.

This is a structural log validator, not authentication of MMIO reads or XNU
execution.  It deliberately does not infer ownership, generation, global
quiescence, client requests, floors, commit readiness or DDR state.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
from typing import Any

MARKER = "yudi-is "
SCHEMA = 1
DOMAIN = "yudi-icc-sampler-v1"
READ_OK = 0
READ_NOT_READ = 1
READ_ERROR = 2
FRESH_BASELINE = 0
FRESH_STABLE = 1
FRESH_CHANGED = 2
FRESH_INCOMPLETE = 3
CMD_STATUS_COMPLETE = 1 << 16
MAX_TCS = 16
SLOTS = 16
TCS_TYPES = 5
SESSION_RE = re.compile(
    r"^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-"
    r"[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"
)

# These are fixed stock-FDT/sampler-core constants, not facts recovered from
# the values being validated.  Group tuples are [type, FDT cursor, count].
EXPECTED_GEOMETRY: tuple[dict[str, Any], ...] = (
    {
        "voter": 0,
        "controller_base": 0x17A00000,
        "drv_window_base": 0x17A20000,
        "drv_index": 2,
        "drv_id": 2,
        "tcs_offset": 0xD00,
        "wait_mask": 3,
        "drv_shift": 12,
        "max_tcs": 8,
        "total_tcs": 8,
        "groups": [[0, 3, 2], [1, 5, 2], [2, 0, 3],
                   [3, 7, 0], [4, 7, 1]],
        "cells": [2, 3, 0, 2, 1, 2, 3, 0, 4, 1],
    },
    {
        "voter": 1,
        "controller_base": 0x0AF20000,
        "drv_window_base": 0x0AF20000,
        "drv_index": 0,
        "drv_id": 0,
        "tcs_offset": 0x1C00,
        "wait_mask": 1,
        "drv_shift": 0,
        "max_tcs": 2,
        "total_tcs": 2,
        "groups": [[0, 0, 1], [1, 1, 1], [2, 0, 0],
                   [3, 2, 0], [4, 2, 0]],
        "cells": [2, 0, 0, 1, 1, 1, 3, 0, 4, 0],
    },
)

RUN_FIELDS = (
    "kind", "schema", "domain", "session", "stage", "rounds",
    "interval_us", "include_display", "geometry_source",
    "xnu_runtime_enumerated", "owner", "generation", "lock_unified",
    "commit_eligible", "send_allowed",
)
GEOMETRY_FIELDS = (
    "kind", "schema", "domain", "session", "voter", "controller_base",
    "drv_window_base", "drv_index", "drv_id", "tcs_offset", "wait_mask",
    "hw_config", "hw_read_status", "cfg_rc", "max_tcs", "total_tcs",
    "groups", "cells",
)
DRV_FIELDS = (
    "kind", "schema", "domain", "session", "seq", "round", "voter",
    "start_ns", "end_ns", "irq_enable", "irq_enable_status",
    "irq_status", "irq_status_status",
)
TCS_FIELDS = (
    "kind", "schema", "domain", "session", "seq", "drv_seq", "round",
    "voter", "tcs", "group", "group_offset", "start_ns", "end_ns",
    "control", "control_status", "status", "status_status", "enabled",
    "enabled_status", "wait_mask", "wait_status", "complete_mask",
    "cmd_status_ok_mask", "freshness",
)
CMD_FIELDS = (
    "kind", "schema", "domain", "session", "seq", "drv_seq", "round",
    "voter", "tcs", "slot", "msgid", "msgid_status", "addr",
    "addr_status", "data", "data_status", "cmd_status",
    "cmd_status_read",
)
SUMMARY_FIELDS = (
    "kind", "schema", "domain", "session", "rc", "rounds_completed",
    "drv_records", "tcs_records", "cmd_records", "read_errors",
    "sequence", "owner", "generation", "lock_unified",
    "freshness_scope", "commit_eligible", "send_allowed",
)

VALUE_STATUS = {
    "drv": ("irq_enable_status", "irq_status_status"),
    "tcs": ("control_status", "status_status", "enabled_status",
            "wait_status"),
    "cmd": ("msgid_status", "addr_status", "data_status",
            "cmd_status_read"),
}
DRV_VALUE_FIELDS = (
    ("irq_enable", "irq_enable_status"),
    ("irq_status", "irq_status_status"),
)
VALUE_FIELDS = {
    "tcs": (("control", "control_status"),
            ("status", "status_status"),
            ("enabled", "enabled_status"),
            ("wait_mask", "wait_status")),
    "cmd": (("msgid", "msgid_status"), ("addr", "addr_status"),
            ("data", "data_status"), ("cmd_status", "cmd_status_read")),
}


class ParseError(ValueError):
    """The input is not a complete, internally consistent stage30 run."""


class _LogRecord(dict):
    """JSON object with out-of-band source-line metadata."""

    __slots__ = ("line",)


def _error(message: str, line: int | None = None) -> ParseError:
    prefix = f"line {line}: " if line is not None else ""
    return ParseError(prefix + message)


def _no_duplicate_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    result: dict[str, Any] = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON key {key!r}")
        result[key] = value
    return result


def records(text: str) -> list[dict[str, Any]]:
    """Return marked JSON objects with out-of-band input line metadata."""
    found: list[dict[str, Any]] = []
    for line_number, line in enumerate(text.splitlines(), 1):
        marker = line.find(MARKER)
        if marker < 0:
            continue
        payload = line[marker + len(MARKER):]
        try:
            record = json.loads(payload, object_pairs_hook=_no_duplicate_keys)
        except (json.JSONDecodeError, UnicodeError, ValueError) as exc:
            raise _error(f"invalid marked JSON: {exc}", line_number) from exc
        if not isinstance(record, dict):
            raise _error("marked JSON record must be an object", line_number)
        item = _LogRecord(record)
        item.line = line_number
        found.append(item)
    return found


def _integer(record: dict[str, Any], field: str, *, minimum: int = 0,
             maximum: int | None = None, line: int | None = None) -> int:
    value = record.get(field)
    if line is None:
        line = record.line
    # bool is an int subclass but is not a JSON integer for this contract.
    if type(value) is not int or value < minimum:
        raise _error(f"{record.get('kind', 'record')}.{field} must be "
                     f"an integer >= {minimum}", line)
    if maximum is not None and value > maximum:
        raise _error(f"{record.get('kind', 'record')}.{field} must be "
                     f"<= {maximum}", line)
    return value


def _fixed_integer(record: dict[str, Any], field: str, expected: int,
                   line: int | None = None) -> None:
    value = record.get(field)
    if type(value) is not int or value != expected:
        raise _error(f"{record.get('kind', 'record')}.{field} must be "
                     f"the integer {expected}",
                     record.line if line is None else line)


def _exact_fields(record: dict[str, Any], fields: tuple[str, ...]) -> None:
    missing = [field for field in fields if field not in record]
    extra = sorted(set(record) - set(fields))
    if missing:
        raise _error(f"missing fields: {', '.join(missing)}",
                     record.line)
    if extra:
        raise _error(f"unexpected fields: {', '.join(extra)}",
                     record.line)


def _session(value: Any, line: int) -> str:
    if not isinstance(value, str) or not SESSION_RE.fullmatch(value):
        raise _error("session is not a canonical UUID string", line)
    if int(value.replace("-", ""), 16) == 0:
        raise _error("session UUID must be nonzero", line)
    return value.lower()


def _check_common(record: dict[str, Any], session: str | None,
                  allowed_kinds: set[str]) -> str:
    line = record.line
    kind = record.get("kind")
    if not isinstance(kind, str) or kind not in allowed_kinds:
        raise _error(f"unexpected record kind {kind!r}", line)
    _fixed_integer(record, "schema", SCHEMA, line)
    if record.get("domain") != DOMAIN or not isinstance(record.get("domain"), str):
        raise _error(f"unexpected domain {record.get('domain')!r}", line)
    current = _session(record.get("session"), line)
    if session is not None and current != session:
        raise _error("cross-session record in one stage30 log", line)
    return current


def _check_fixed_identity(record: dict[str, Any]) -> None:
    line = record.line
    if record.get("owner") != "unknown":
        raise _error("owner must remain unknown/unverified", line)
    if record.get("generation") != "unknown":
        raise _error("generation must remain unknown/unverified", line)
    for field in ("lock_unified", "commit_eligible", "send_allowed"):
        _fixed_integer(record, field, 0, line)


def _validate_run(run: dict[str, Any]) -> tuple[int, int]:
    _exact_fields(run, RUN_FIELDS)
    line = run.line
    _fixed_integer(run, "stage", 30, line)
    rounds = _integer(run, "rounds", minimum=1, maximum=2)
    _fixed_integer(run, "interval_us", 100000, line)
    if run.get("geometry_source") != "stock_fdt":
        raise _error("run.geometry_source must be stock_fdt", line)
    _fixed_integer(run, "xnu_runtime_enumerated", 0, line)
    include_display = _integer(run, "include_display", maximum=1)
    _check_fixed_identity(run)
    return include_display, rounds


def _validate_geometry(geo: dict[str, Any]) -> None:
    _exact_fields(geo, GEOMETRY_FIELDS)
    line = geo.line
    voter = _integer(geo, "voter", maximum=1)
    expected = EXPECTED_GEOMETRY[voter]
    for field, wanted in expected.items():
        if field in ("voter", "drv_shift"):
            continue
        if type(wanted) is int:
            if type(geo.get(field)) is not int or geo[field] != wanted:
                raise _error(f"unsupported geometry {voter}.{field}: "
                             f"expected integer {wanted}", line)
        elif geo.get(field) != wanted:
            raise _error(f"unsupported geometry {voter}.{field}", line)
    _fixed_integer(geo, "hw_read_status", READ_OK, line)
    _fixed_integer(geo, "cfg_rc", 0, line)
    hw_config = _integer(geo, "hw_config", maximum=0xFFFFFFFF, line=line)
    decoded_max_tcs = (hw_config >> expected["drv_shift"]) & 0x3F
    if decoded_max_tcs != expected["max_tcs"]:
        raise _error(
            f"geometry {voter}.hw_config decodes max_tcs="
            f"{decoded_max_tcs}, expected {expected['max_tcs']}", line)
    if geo["max_tcs"] != decoded_max_tcs:
        raise _error(f"geometry {voter}.max_tcs does not match hw_config",
                     line)

    cells = geo["cells"]
    if (not isinstance(cells, list) or len(cells) != 10 or
            any(type(value) is not int or value < 0 for value in cells)):
        raise _error("geometry.cells must contain ten nonnegative integers",
                     line)
    groups = geo["groups"]
    if not isinstance(groups, list) or len(groups) != TCS_TYPES:
        raise _error("geometry.groups must contain five entries", line)

    # groups[] is emitted in TCS type order, but offsets were snapshotted in
    # FDT cells[] order.  Rebuild that separate cursor here.  In particular,
    # a zero-count FDT group retains the current cursor and does not advance
    # it, while later groups may share the same numeric offset.
    fdt_offsets: dict[int, int] = {}
    fdt_counts: dict[int, int] = {}
    cursor = 0
    total = 0
    seen_types: set[int] = set()
    for index in range(0, len(cells), 2):
        group_type = cells[index]
        count = cells[index + 1]
        if group_type >= TCS_TYPES:
            raise _error("geometry cell has unsupported group type", line)
        if group_type in seen_types:
            raise _error("duplicate geometry group type in cells", line)
        seen_types.add(group_type)
        fdt_offsets[group_type] = cursor
        fdt_counts[group_type] = count
        if count > MAX_TCS or total + count > expected["max_tcs"]:
            raise _error("geometry group count exceeds capacity", line)
        cursor += count
        total += count
    if seen_types != set(range(TCS_TYPES)):
        raise _error("geometry cells must define all five group types", line)
    if total != expected["total_tcs"]:
        raise _error("geometry total_tcs does not match group counts", line)

    for index, group in enumerate(groups):
        if (not isinstance(group, list) or len(group) != 3 or
                any(type(value) is not int or value < 0 for value in group)):
            raise _error("each geometry group must be [type,offset,count]",
                         line)
        group_type, offset, count = group
        if group_type != index:
            raise _error("geometry groups must be emitted in type order 0..4",
                         line)
        if offset != fdt_offsets[group_type]:
            raise _error(f"geometry group {group_type} has wrong FDT cursor",
                         line)
        if count != fdt_counts[group_type]:
            raise _error(f"geometry group {group_type} has wrong count", line)


def _check_status(record: dict[str, Any], field: str,
                  line: int) -> tuple[int, bool]:
    status = _integer(record, field, maximum=READ_ERROR, line=line)
    if status == READ_NOT_READ:
        raise _error(f"{field}=NOT_READ is not emitted by this sampler", line)
    return status, status == READ_ERROR


def _raw_snapshot(tcs: dict[str, Any], commands: list[dict[str, Any]],
                  complete: bool) -> dict[str, Any]:
    """Return only validly observed raw words; failed reads become None."""
    snapshot: dict[str, Any] = {}
    for field, status_field in VALUE_FIELDS["tcs"]:
        snapshot[field] = (tcs[field]
                           if tcs[status_field] == READ_OK else None)
    slots: list[dict[str, Any]] = []
    for command in commands:
        values = {}
        for field, status_field in VALUE_FIELDS["cmd"]:
            values[field] = (command[field]
                             if command[status_field] == READ_OK else None)
        slots.append(values)
    snapshot["commands"] = slots
    # The C core retains raw words for comparison only when the entire
    # current and previous snapshots are complete.
    snapshot["_comparable"] = complete
    return snapshot


def _same_values(current: dict[str, Any], previous: dict[str, Any]) -> bool:
    for field, _ in VALUE_FIELDS["tcs"]:
        if current[field] != previous[field]:
            return False
    for index in range(SLOTS):
        for field, _ in VALUE_FIELDS["cmd"]:
            if (current["commands"][index][field] !=
                    previous["commands"][index][field]):
                return False
    return True


def parse_log(text: str, allow_read_errors: bool = False) -> dict[str, Any]:
    """Parse one complete stage30 run and return deterministic normalized data.

    Read errors can be retained with ``allow_read_errors=True`` after all
    structural, freshness and summary checks.  They are never converted into
    zero-valued hardware observations and never make ``complete`` true.
    """
    marked = list(records(text))
    if not marked:
        raise ParseError("no marked yudi-is JSON records")

    session: str | None = None
    for record in marked:
        session = _check_common(
            record, session, {"run", "geometry", "drv", "tcs", "cmd",
                              "summary"})
    assert session is not None

    runs = [r for r in marked if r["kind"] == "run"]
    summaries = [r for r in marked if r["kind"] == "summary"]
    geometries = [r for r in marked if r["kind"] == "geometry"]
    if len(runs) != 1:
        raise ParseError(f"expected exactly one run, found {len(runs)}")
    if len(summaries) != 1:
        raise ParseError(f"expected exactly one summary, found {len(summaries)}")
    if marked[-1]["kind"] != "summary" or marked[-1] is not summaries[0]:
        raise _error("summary must be the last marked yudi-is record",
                     summaries[0].line)
    if not geometries:
        raise ParseError("at least one geometry record is required")

    run = runs[0]
    include_display, requested_rounds = _validate_run(run)
    expected_voters = 2 if include_display else 1
    if len(geometries) != expected_voters:
        raise ParseError(
            f"run enables {expected_voters} voter(s), found {len(geometries)} "
            "geometry records")
    seen_geometry: set[int] = set()
    geometry_by_voter: dict[int, dict[str, Any]] = {}
    for geo in geometries:
        _validate_geometry(geo)
        voter = geo["voter"]
        if voter >= expected_voters:
            raise _error("geometry for voter disabled by run", geo.line)
        if voter in seen_geometry:
            raise _error(f"duplicate geometry for voter {voter}",
                         geo.line)
        seen_geometry.add(voter)
        geometry_by_voter[voter] = geo
    if seen_geometry != set(range(expected_voters)):
        raise ParseError("missing geometry for an enabled voter")

    summary = summaries[0]
    _exact_fields(summary, SUMMARY_FIELDS)
    _check_fixed_identity(summary)
    if (not isinstance(summary.get("freshness_scope"), str) or
            summary.get("freshness_scope") != "read_stable_only"):
        raise _error("summary.freshness_scope must be read_stable_only",
                     summary.line)

    expected_keys: set[tuple[int, int, int]] = set()
    group_by_tcs: dict[tuple[int, int], tuple[int, int]] = {}
    for voter, geo in geometry_by_voter.items():
        for tcs in range(geo["total_tcs"]):
            matches = [
                (group_type, offset)
                for group_type, offset, count in geo["groups"]
                if count and offset <= tcs < offset + count
            ]
            if len(matches) != 1:
                raise ParseError(f"geometry does not map TCS {tcs} uniquely")
            group_by_tcs[(voter, tcs)] = matches[0]
            for round_index in range(requested_rounds):
                expected_keys.add((round_index, voter, tcs))

    expected_observations: list[tuple[str, int, int, int | None]] = []
    for round_index in range(requested_rounds):
        for voter in sorted(geometry_by_voter):
            expected_observations.append(("drv", round_index, voter, None))
            for tcs in range(geometry_by_voter[voter]["total_tcs"]):
                expected_observations.append(("tcs", round_index, voter, tcs))

    drv_by_key: dict[tuple[int, int], dict[str, Any]] = {}
    tcs_by_key: dict[tuple[int, int, int], dict[str, Any]] = {}
    sequence = 0
    read_errors = 0
    complete = True
    rounds_completed = 0

    index = 0
    observation_index = 0
    while index < len(marked):
        record = marked[index]
        kind = record["kind"]
        line = record.line
        if kind in ("run", "geometry", "summary"):
            index += 1
            continue

        round_index = _integer(record, "round", maximum=requested_rounds - 1,
                               line=line)
        voter = _integer(record, "voter", maximum=1, line=line)
        if voter not in geometry_by_voter:
            raise _error("record for disabled/missing voter", line)

        if kind == "drv":
            _exact_fields(record, DRV_FIELDS)
            expected = (expected_observations[observation_index]
                        if observation_index < len(expected_observations)
                        else None)
            if expected != ("drv", round_index, voter, None):
                raise _error("DRV/TCS records violate round/voter sampling "
                             "order", line)
            observation_index += 1
            key = (round_index, voter)
            if key in drv_by_key:
                raise _error(f"duplicate DRV for round/voter {key}", line)
            seq = _integer(record, "seq", minimum=1, line=line)
            if "drv_seq" in record:
                raise _error("DRV JSON must not invent a drv_seq field", line)
            for field in ("irq_enable", "irq_status"):
                _integer(record, field, maximum=0xFFFFFFFF, line=line)
            _integer(record, "start_ns", maximum=0xFFFFFFFFFFFFFFFF,
                     line=line)
            _integer(record, "end_ns", maximum=0xFFFFFFFFFFFFFFFF, line=line)
            if seq != sequence + 1:
                raise _error("DRV/TCS sequence must be consecutive from 1 "
                             "and globally increasing", line)
            sequence = seq
            for field in VALUE_STATUS["drv"]:
                _, failed = _check_status(record, field, line)
                if failed:
                    read_errors += 1
                    complete = False
            drv_by_key[key] = record
            index += 1
            continue

        if kind != "tcs":
            raise _error(f"command outside its immediately preceding TCS",
                         line)

        _exact_fields(record, TCS_FIELDS)
        tcs = _integer(record, "tcs", maximum=MAX_TCS - 1, line=line)
        key = (round_index, voter, tcs)
        if key not in expected_keys:
            raise _error(f"unexpected TCS key {key}", line)
        expected = (expected_observations[observation_index]
                    if observation_index < len(expected_observations)
                    else None)
        if expected != ("tcs", round_index, voter, tcs):
            raise _error("DRV/TCS records violate round/voter/TCS sampling "
                         "order", line)
        observation_index += 1
        if key in tcs_by_key:
            raise _error(f"duplicate TCS for {key}", line)
        seq = _integer(record, "seq", minimum=1, line=line)
        drv_seq = _integer(record, "drv_seq", minimum=1, line=line)
        if seq != sequence + 1:
            raise _error("DRV/TCS sequence must be consecutive from 1 "
                         "and globally increasing", line)
        if drv_seq >= seq:
            raise _error("TCS drv_seq must precede its own seq", line)
        drv = drv_by_key.get((round_index, voter))
        if drv is None or drv["seq"] != drv_seq:
            raise _error("TCS drv_seq does not match this round's DRV", line)
        sequence = seq

        group = _integer(record, "group", maximum=TCS_TYPES - 1, line=line)
        group_offset = _integer(record, "group_offset", maximum=MAX_TCS - 1,
                                line=line)
        expected_group, expected_offset = group_by_tcs[(voter, tcs)]
        if group != expected_group:
            raise _error("TCS group does not match geometry", line)
        if group_offset != expected_offset:
            raise _error("TCS group_offset must be the core global group "
                         "start offset", line)

        tcs_failed = False
        for field in VALUE_STATUS["tcs"]:
            _, failed = _check_status(record, field, line)
            if failed:
                read_errors += 1
                tcs_failed = True
                complete = False
        for field in ("control", "status", "enabled", "wait_mask",
                      "complete_mask", "cmd_status_ok_mask"):
            _integer(record, field, maximum=0xFFFFFFFF, line=line)
        _integer(record, "start_ns", maximum=0xFFFFFFFFFFFFFFFF, line=line)
        _integer(record, "end_ns", maximum=0xFFFFFFFFFFFFFFFF, line=line)
        freshness = _integer(record, "freshness", maximum=3, line=line)

        index += 1
        commands: list[dict[str, Any]] = []
        slots_seen: set[int] = set()
        while index < len(marked) and marked[index]["kind"] == "cmd":
            command = marked[index]
            command_line = command.line
            _exact_fields(command, CMD_FIELDS)
            for field in ("round", "voter", "tcs"):
                _integer(command, field,
                         maximum=(requested_rounds - 1 if field == "round"
                                  else 1 if field == "voter"
                                  else MAX_TCS - 1),
                         line=command_line)
                if command[field] != record[field]:
                    raise _error(f"command {field} does not match its TCS",
                                 command_line)
            _fixed_integer(command, "seq", seq, command_line)
            _fixed_integer(command, "drv_seq", drv_seq, command_line)
            slot = _integer(command, "slot", maximum=SLOTS - 1,
                            line=command_line)
            if slot in slots_seen:
                raise _error(f"duplicate command slot {slot} for {key}",
                             command_line)
            expected_slot = len(commands)
            if slot != expected_slot:
                raise _error("16 commands must immediately follow their TCS "
                             "in slot order 0..15", command_line)
            slots_seen.add(slot)
            for field in VALUE_STATUS["cmd"]:
                _, failed = _check_status(command, field, command_line)
                if failed:
                    read_errors += 1
                    tcs_failed = True
                    complete = False
            for field in ("msgid", "addr", "data", "cmd_status"):
                _integer(command, field, maximum=0xFFFFFFFF,
                         line=command_line)
            commands.append(command)
            index += 1

        if len(commands) != SLOTS:
            raise _error(f"TCS {key} has {len(commands)} commands; expected 16",
                         line)

        expected_ok_mask = 0
        expected_complete_mask = 0
        for slot, command in enumerate(commands):
            if command["cmd_status_read"] == READ_OK:
                expected_ok_mask |= 1 << slot
                if command["cmd_status"] & CMD_STATUS_COMPLETE:
                    expected_complete_mask |= 1 << slot
        if record["cmd_status_ok_mask"] != expected_ok_mask:
            raise _error("TCS cmd_status_ok_mask mismatch", line)
        if record["complete_mask"] != expected_complete_mask:
            raise _error("TCS complete_mask mismatch", line)

        current_complete = not tcs_failed
        snapshot = _raw_snapshot(record, commands, current_complete)
        previous = tcs_by_key.get((round_index - 1, voter, tcs))
        expected_freshness: int
        if not current_complete:
            expected_freshness = FRESH_INCOMPLETE
        elif round_index == 0:
            expected_freshness = FRESH_BASELINE
        elif previous is None:
            expected_freshness = FRESH_INCOMPLETE
        else:
            previous_snapshot = previous["_snapshot"]
            if not previous_snapshot["_comparable"]:
                expected_freshness = FRESH_INCOMPLETE
            elif _same_values(snapshot, previous_snapshot):
                expected_freshness = FRESH_STABLE
            else:
                expected_freshness = FRESH_CHANGED
        if freshness != expected_freshness:
            raise _error(f"TCS freshness mismatch: expected "
                         f"{expected_freshness}, got {freshness}", line)

        normalized = dict(record)
        normalized["commands"] = commands
        normalized["_snapshot"] = snapshot
        tcs_by_key[key] = normalized

    missing_drv = {
        (round_index, voter)
        for round_index in range(requested_rounds)
        for voter in geometry_by_voter
        if (round_index, voter) not in drv_by_key
    }
    if missing_drv:
        raise ParseError(f"missing DRV records: {sorted(missing_drv)}")
    missing_tcs = expected_keys - set(tcs_by_key)
    if missing_tcs:
        raise ParseError(f"missing TCS records: {sorted(missing_tcs)}")

    # Rounds are complete only when every voter/TCS for the prefix is present.
    # The exact key checks above ensure that a completed round has no holes.
    for round_index in range(requested_rounds):
        if all((round_index, voter) in drv_by_key for voter in geometry_by_voter):
            if all((round_index, voter, tcs) in tcs_by_key
                   for voter, geo in geometry_by_voter.items()
                   for tcs in range(geo["total_tcs"])):
                rounds_completed = round_index + 1

    actual_drv = len(drv_by_key)
    actual_tcs = len(tcs_by_key)
    actual_cmd = actual_tcs * SLOTS
    expected_summary = {
        "rounds_completed": rounds_completed,
        "drv_records": actual_drv,
        "tcs_records": actual_tcs,
        "cmd_records": actual_cmd,
        "read_errors": read_errors,
        "sequence": sequence,
    }
    for field, actual in expected_summary.items():
        wanted = _integer(summary, field,
                          maximum=0xFFFFFFFF if field != "rounds_completed"
                          else requested_rounds,
                          line=summary.line)
        if wanted != actual:
            raise _error(f"summary.{field}={wanted} does not match "
                         f"validated actual value {actual}", summary.line)

    rc = _integer(summary, "rc", minimum=-2**31, maximum=0,
                  line=summary.line)
    if read_errors:
        if rc != -64:
            raise _error("summary.rc must be -64 when read_errors is nonzero",
                         summary.line)
        if not allow_read_errors:
            raise ParseError(
                "read errors present; pass allow_read_errors=True to retain "
                "the incomplete evidence")
    elif rc != 0:
        raise _error("summary.rc must be zero when no read errors are present",
                     summary.line)

    geometry_output: list[dict[str, Any]] = []
    for voter in sorted(geometry_by_voter):
        geo = geometry_by_voter[voter]
        geometry_output.append({
            field: geo[field]
            for field in (
                "voter", "controller_base", "drv_window_base", "drv_index",
                "drv_id", "tcs_offset", "wait_mask", "hw_config",
                "hw_read_status", "cfg_rc", "max_tcs", "total_tcs",
                "groups", "cells",
            )
        })

    rounds_output: list[dict[str, Any]] = []
    for round_index in range(rounds_completed):
        voters_output: list[dict[str, Any]] = []
        for voter in sorted(geometry_by_voter):
            drv = drv_by_key[(round_index, voter)]
            drv_output = {
                field: drv[field]
                for field in (
                    "seq", "round", "voter", "start_ns", "end_ns",
                    "irq_enable", "irq_enable_status", "irq_status",
                    "irq_status_status",
                )
            }
            for field, status_field in DRV_VALUE_FIELDS:
                drv_output[field] = (
                    drv[field] if drv[status_field] == READ_OK else None)
            tcs_output: list[dict[str, Any]] = []
            for tcs in range(geometry_by_voter[voter]["total_tcs"]):
                event = tcs_by_key[(round_index, voter, tcs)]
                commands_output: list[dict[str, Any]] = []
                for command in event["commands"]:
                    command_output: dict[str, Any] = {
                        "seq": command["seq"],
                        "drv_seq": command["drv_seq"],
                        "round": command["round"],
                        "voter": command["voter"],
                        "tcs": command["tcs"],
                        "slot": command["slot"],
                    }
                    for field, status_field in VALUE_FIELDS["cmd"]:
                        # A failed read is retained as null, never as the zero
                        # invented by the C failure path.
                        command_output[field] = (
                            command[field]
                            if command[status_field] == READ_OK else None)
                        command_output[status_field] = command[status_field]
                    commands_output.append(command_output)
                tcs_item = {
                    field: event[field]
                    for field in (
                        "seq", "drv_seq", "round", "voter", "tcs", "group",
                        "group_offset", "start_ns", "end_ns", "control",
                        "control_status", "status", "status_status",
                        "enabled", "enabled_status", "wait_mask",
                        "wait_status", "complete_mask",
                        "cmd_status_ok_mask", "freshness",
                    )
                }
                for field, status_field in VALUE_FIELDS["tcs"]:
                    if tcs_item[status_field] != READ_OK:
                        tcs_item[field] = None
                tcs_item["commands"] = commands_output
                tcs_output.append(tcs_item)
            voters_output.append({
                "voter": voter,
                "drv": drv_output,
                "tcs": tcs_output,
            })
        rounds_output.append({"round": round_index, "voters": voters_output})

    summary_output = {field: summary[field] for field in (
        "rc", "rounds_completed", "drv_records", "tcs_records",
        "cmd_records", "read_errors", "sequence", "freshness_scope",
    )}
    capabilities = {
        "commit_eligible": False,
        "send_allowed": False,
        "absolute_commit_allowed": False,
        "real_ddr_commit": False,
        "ddr_commit": False,
        "global_quiescence_verified": False,
        "all_client_requests_complete": False,
        "floor_runtime_observed": False,
        "freshness_scope": "read_stable_only",
    }
    provenance = {
        "source": "stage30_relative_log",
        "geometry": "stock_fdt_static",
        "uuid": "xnu_bootsessionuuid",
        "mmio": "returned_cpu_reads",
        "owner": "unverified",
        "generation": "unverified",
        "freshness": "unverified",
        "authenticity": (
            "JSONL structure and internal consistency only; MMIO, XNU "
            "execution, owner, generation and global system state are not "
            "authenticated"
        ),
    }
    return {
        "schema": SCHEMA,
        "domain": DOMAIN,
        "session": session,
        "complete": complete and rc == 0 and rounds_completed == requested_rounds,
        "geometry": geometry_output,
        "rounds": rounds_output,
        "summary": summary_output,
        "capabilities": capabilities,
        "provenance": provenance,
        "source": {"format": "yudi-icc-sampler-v1-jsonl"},
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--allow-read-errors", action="store_true")
    args = parser.parse_args()
    report = parse_log(args.log.read_text(errors="replace"),
                       allow_read_errors=args.allow_read_errors)
    rendered = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.output:
        args.output.write_text(rendered)
    else:
        sys.stdout.write(rendered)


if __name__ == "__main__":
    main()
