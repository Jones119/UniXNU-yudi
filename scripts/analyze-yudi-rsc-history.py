#!/usr/bin/env python3
"""Classify retained yudi apps-RSC CMD history without generating requests.

This is an offline evidence tool. It consumes a route26b text log, the saved
command-db directory and optional aux values. It never accesses a device,
reconstructs a voter aggregate or emits a sendable TCS command list.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
REAL_ROUTE26_AUX_MISSING = (
    'CE0', 'MM0', 'MM1', 'QUP0', 'QUP1', 'QUP2',
    'SH1', 'SN0', 'SN1', 'SN2',
)
AUX_RE = re.compile(
    r'rsc(?:28|29) aux\[(?P<index>\d+)\] (?P<name>\S+) '
    r'db_rc=(?P<db_rc>-?\d+) lookup_rc=(?P<lookup_rc>-?\d+) '
    r'decode_rc=(?P<decode_rc>-?\d+) slave=(?P<slave>\d+) '
    r'addr=(?P<address>[0-9a-fA-F]+) len=(?P<aux_bytes>\d+) '
    r'unit=(?P<unit>\d+) width=(?P<width>\d+) vcd=(?P<vcd>\d+) '
    r'reserved=(?P<reserved>\d+) raw=(?P<raw>[0-9a-fA-F]{16}|unavailable)')
SAMPLE_RE = re.compile(
    r'rsc28 sample=(?P<sample>\d+) nonzero=(?P<nonzero>\d+) '
    r'cmd_changes=(?P<cmd_changes>\d+) '
    r'control_changes=(?P<control_changes>\d+) '
    r'read_failures=(?P<read_failures>\d+)'
    r'(?: cumulative_read_failures=(?P<cumulative_read_failures>\d+))?')
SERIES_SUMMARY_RE = re.compile(
    r'rsc28 summary scan=(?P<scan>\w+) samples=(?P<samples>\d+) '
    r'tcs=(?P<tcs>\d+) nonzero_word_observations=(?P<nonzero_word_observations>\d+) '
    r'cmd_changes=(?P<cmd_changes>\d+) '
    r'control_changes=(?P<control_changes>\d+) '
    r'read_failures=(?P<read_failures>\d+)')
STATE_RE = re.compile(
    r'rsc28 tcs-state sample=(?P<sample>\d+) tcs=(?P<tcs>\d+) '
    r'control=(?P<control>[0-9a-fA-F]+) status=(?P<status>[0-9a-fA-F]+) '
    r'enabled=(?P<enabled>[0-9a-fA-F]+) wait=(?P<wait>[0-9a-fA-F]+) '
    r'irq=(?P<irq>[0-9a-fA-F]+) changed=(?P<changed>\d+)')
LOG_RE = re.compile(
    r'rsc(?P<stage>26|28|29) cmd '
    r'(?:(?:sample=(?P<sample>\d+)|seq=(?P<seq>\d+)) )?'
    r'tcs=(?P<tcs>\d+) slot=(?P<slot>\d+) '
    r'msgid=(?P<msgid>[0-9a-fA-F]+) addr=(?P<address>[0-9a-fA-F]+) '
    r'data=(?P<data>[0-9a-fA-F]+) status=(?P<status>[0-9a-fA-F]+) '
    r'enabled=(?P<enabled>\d+)'
    r'(?: bcm=(?P<bcm>\d+) commit=(?P<commit>\d+) '
    r'valid=(?P<valid>\d+) x=(?P<x>\d+) y=(?P<y>\d+))?')
COMMIT = 1 << 30
VALID = 1 << 29
VOTE_MASK = 0x3FFF
RESP_REQ = 1 << 8
ISSUED = 1 << 8
COMPLETE = 1 << 16


def load_directory(path: Path) -> dict[int, dict]:
    raw = json.loads(path.read_text())
    result = {}
    for entry in raw.get('entries', []):
        address = entry.get('address', 0)
        if address and entry.get('name'):
            result[address] = dict(entry)
    return result


def load_values(path: Path) -> dict[str, dict]:
    raw = json.loads(path.read_text())
    return {name: dict(value) for name, value in raw.get('resources', {}).items()}


def parse_log(path: Path) -> list[dict]:
    records = []
    for line_number, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
        match = LOG_RE.search(line)
        if not match:
            continue
        item = match.groupdict()
        record = {'line': line_number, 'stage': int(item['stage']),
                  'sample': int(item['sample']) if item['sample'] else 0,
                  'seq': int(item['seq']) if item.get('seq') else None}
        for key in ('tcs', 'slot', 'enabled'):
            record[key] = int(item[key])
        for key in ('bcm', 'commit', 'valid', 'x', 'y'):
            record[key] = int(item[key]) if item[key] is not None else None
        for key in ('msgid', 'address', 'data', 'status'):
            record[key] = int(item[key], 16)
        if record['commit'] is None:
            record['commit'] = (record['data'] >> 30) & 1
            record['valid'] = (record['data'] >> 29) & 1
            record['x'] = (record['data'] >> 14) & VOTE_MASK
            record['y'] = record['data'] & VOTE_MASK
        records.append(record)
    return records


def aux_logical_lines(path: Path):
    pending = None
    for line_number, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
        if pending is not None:
            payload = line.rsplit('yudi-gpuclk:', 1)[-1].strip()
            if re.fullmatch(r'[0-9a-fA-F]{16}', payload):
                yield pending[0], pending[1] + payload
                pending = None
                continue
            yield pending
            pending = None
        if 'rsc28 aux[' in line and re.search(r'\braw=\s*$', line):
            pending = (line_number, line)
        else:
            yield line_number, line
    if pending is not None:
        yield pending


def parse_aux(path: Path) -> list[dict]:
    rows = []
    for line_number, line in aux_logical_lines(path):
        match = AUX_RE.search(line)
        if not match:
            marker = re.search(r'rsc28 aux\[(\d+)\] (\S+)', line)
            if marker:
                rows.append({
                    'line': line_number,
                    'index': int(marker.group(1)),
                    'name': marker.group(2),
                    'ok': False,
                    'error': 'malformed',
                    'aux_hex': None,
                })
            continue
        item = match.groupdict()
        raw = item['raw']
        row = {
            'line': line_number,
            'index': int(item['index']),
            'name': item['name'],
            'db_rc': int(item['db_rc']),
            'lookup_rc': int(item['lookup_rc']),
            'decode_rc': int(item['decode_rc']),
            'slave': int(item['slave']),
            'address': int(item['address'], 16),
            'aux_bytes': int(item['aux_bytes']),
            'unit': int(item['unit']),
            'width': int(item['width']),
            'vcd': int(item['vcd']),
            'reserved': int(item['reserved']),
            'aux_hex': raw if raw != 'unavailable' else None,
        }
        row['ok'] = (row['db_rc'] == 0 and row['lookup_rc'] == 0 and
                     row['decode_rc'] == 0 and row['slave'] == 5 and
                     row['aux_bytes'] == 8 and row['aux_hex'] is not None)
        row['error'] = None if row['ok'] else 'lookup_decode_or_length'
        if row['ok']:
            expected = {
                'unit': int.from_bytes(bytes.fromhex(raw[:8]), 'little'),
                'width': int.from_bytes(bytes.fromhex(raw[8:12]), 'little'),
                'vcd': int(raw[12:14], 16),
                'reserved': int(raw[14:16], 16),
            }
            row['raw_consistent'] = all(row[key] == value for key, value in expected.items())
            row['ok'] = row['raw_consistent']
            if not row['ok']:
                row['error'] = 'raw_field_mismatch'
        else:
            row['raw_consistent'] = False
        rows.append(row)
    return rows


def validate_aux_against_directory(rows: list[dict], directory: dict[int, dict]) -> list[str]:
    errors = []
    for row in rows:
        if not row.get('ok'):
            continue
        entry = directory.get(row['address'])
        if not entry or entry.get('name') != row['name']:
            errors.append(f'{row["name"]}:address_not_in_directory')
            continue
        if 'slave' in entry and entry['slave'] != row['slave']:
            errors.append(f'{row["name"]}:slave_mismatch')
        if entry.get('aux_bytes') not in (None, row['aux_bytes']):
            errors.append(f'{row["name"]}:length_mismatch')
    return errors


def same_boot_session(log_dir: Path, session: str):
    import json
    cycle_path = log_dir / 'cycle.json'
    if not cycle_path.is_file():
        return None
    try:
        actual = json.loads(cycle_path.read_text())['header']['boot_session']
    except (OSError, ValueError, KeyError, TypeError):
        return None
    return actual == session


def merge_aux_values(values: dict[str, dict], rows: list[dict],
                     source: str) -> dict[str, dict]:
    merged = {name: dict(value) for name, value in values.items()}
    for row in rows:
        if not row.get('ok'):
            continue
        name = row['name']
        decoded = {
            'slave': row['slave'],
            'address': row['address'],
            'aux_bytes': row['aux_bytes'],
            'aux_hex': row['aux_hex'],
            'unit': row['unit'],
            'width': row['width'],
            'vcd': row['vcd'],
            'reserved': row['reserved'],
            'source': source,
        }
        expected_unit = int.from_bytes(bytes.fromhex(row['aux_hex'][:8]), 'little')
        expected_width = int.from_bytes(bytes.fromhex(row['aux_hex'][8:12]), 'little')
        expected_vcd = int(row['aux_hex'][12:14], 16)
        expected_reserved = int(row['aux_hex'][14:16], 16)
        if (row['unit'], row['width'], row['vcd'], row['reserved']) != (
                expected_unit, expected_width, expected_vcd, expected_reserved):
            raise ValueError(f'{name}: decoded fields disagree with raw aux')
        if name in merged:
            previous = merged[name]
            for key in ('slave', 'address', 'aux_hex', 'unit', 'width', 'vcd', 'reserved'):
                if key in previous and previous[key] != decoded[key]:
                    raise ValueError(
                        f'{name}: conflicting {key}: {previous[key]!r} != {decoded[key]!r}')
        merged.setdefault(name, {}).update(decoded)
    return merged


def parse_series(path: Path) -> dict:
    samples = {}
    states = []
    command_changes = []
    summary = None
    for line_number, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
        match = SAMPLE_RE.search(line)
        if match:
            item = match.groupdict()
            sample = int(item['sample'])
            row = {}
            for key, value in item.items():
                if key == 'sample' or value is None:
                    continue
                row[key] = int(value)
            row['read_failure_scope'] = (
                'delta_and_cumulative'
                if item.get('cumulative_read_failures') is not None
                else 'legacy_cumulative')
            samples[sample] = row
            continue
        match = STATE_RE.search(line)
        if match:
            item = match.groupdict()
            state = {'line': line_number,
                     'sample': int(item['sample']), 'tcs': int(item['tcs']),
                     'changed': int(item['changed'])}
            for key in ('control', 'status', 'enabled', 'wait', 'irq'):
                state[key] = int(item[key], 16)
            states.append(state)
            continue
        match = LOG_RE.search(line)
        if match and match.group('stage') == '28':
            record = parse_log_line(match, line_number)
            if record['sample'] > 0:
                command_changes.append(record)
            continue
        match = SERIES_SUMMARY_RE.search(line)
        if match:
            item = match.groupdict()
            summary = {'scan': item['scan']}
            for key in ('samples', 'tcs', 'nonzero_word_observations',
                        'cmd_changes', 'control_changes', 'read_failures'):
                summary[key] = int(item[key])
    scopes = {row['read_failure_scope'] for row in samples.values()}
    return {
        'observation_mode': 'sample0_nonzero_baseline_then_changes_only',
        'complete_tcs_snapshots': False,
        'read_failure_scope': (sorted(scopes)[0] if len(scopes) == 1
                               else 'mixed_or_unknown'),
        'samples': samples,
        'states': states,
        'command_changes': command_changes,
        'summary': summary,
        'freshness': 'unknown_between_samples',
        'ownership': 'unknown',
    }


STATE29_RE = re.compile(
    r'rsc29 state seq=(?P<seq>\d+) tcs=(?P<tcs>\d+) '
    r'control=(?P<control>[0-9a-fA-F]+) status=(?P<status>[0-9a-fA-F]+) '
    r'enabled=(?P<enabled>[0-9a-fA-F]+) wait=(?P<wait>[0-9a-fA-F]+) '
    r'irq=(?P<irq>[0-9a-fA-F]+) complete_mask=(?P<complete_mask>[0-9a-fA-F]+) '
    r'activity=(?P<activity>\d+) completion=(?P<completion>\d+) '
    r'ownership=(?P<ownership>\S+) freshness=(?P<freshness>\S+)')
CONFIG29_RE = re.compile(
    r'rsc29 config hw=(?P<hw>[0-9a-fA-F]+) rc=(?P<rc>-?\d+) '
    r'max_tcs=(?P<max_tcs>\d+) ncpt=(?P<ncpt>\d+) total=(?P<total>\d+) '
    r'active=(?P<active>\d+)@(?P<active_start>\d+) '
    r'sleep=(?P<sleep>\d+)@(?P<sleep_start>\d+) '
    r'wake=(?P<wake>\d+)@(?P<wake_start>\d+) '
    r'control=(?P<control>\d+)@(?P<control_start>\d+) '
    r'fast=(?P<fast>\d+)@(?P<fast_start>\d+)')
SUMMARY29_RE = re.compile(
    r'rsc29 summary aux_ok=(?P<aux_ok>\d+)/(?P<aux_total>\d+) '
    r'db_rc=(?P<db_rc>-?\d+) cfg_rc=(?P<cfg_rc>-?\d+) '
    r'tcs_limit=(?P<tcs_limit>\d+) records=(?P<records>\d+) '
    r'read_failures=(?P<read_failures>\d+) ownership=(?P<ownership>\S+) '
    r'generation=(?P<generation>\S+) lock_unified=(?P<lock_unified>\d+) '
    r'aggregate_from_history=(?P<aggregate_from_history>\d+) '
    r'client_requests=(?P<client_requests>\S+) rpmh_writes=(?P<rpmh_writes>\d+)')


def parse_stage29(path: Path) -> dict:
    config = None
    states = []
    summary = None
    for line_number, line in enumerate(
            path.read_text(errors='replace').splitlines(), 1):
        match = CONFIG29_RE.search(line)
        if match:
            item = match.groupdict()
            config = {'line': line_number}
            for key, value in item.items():
                config[key] = int(value, 16) if key == 'hw' else int(value)
            continue
        match = STATE29_RE.search(line)
        if match:
            item = match.groupdict()
            state = {'line': line_number}
            for key, value in item.items():
                if key in ('ownership', 'freshness'):
                    state[key] = value
                elif key in ('control', 'status', 'enabled', 'wait', 'irq',
                             'complete_mask'):
                    state[key] = int(value, 16)
                else:
                    state[key] = int(value)
            states.append(state)
            continue
        match = SUMMARY29_RE.search(line)
        if match:
            item = match.groupdict()
            summary = {'line': line_number}
            for key, value in item.items():
                if key in ('ownership', 'generation', 'client_requests'):
                    summary[key] = value
                else:
                    summary[key] = int(value)
    sequences = sorted({state['seq'] for state in states})
    return {
        'config': config,
        'states': states,
        'summary': summary,
        'sequences': sequences,
        'observation_mode': 'one_complete_nonzero_cmd_snapshot_per_sequence',
        'ownership': 'unknown',
        'freshness': 'read_snapshot_only',
        'aggregate_from_history': False,
        'echo_eligible': False,
    }


def compare_retained_records(current: list[dict], previous: list[dict]) -> dict:
    def keyed(records):
        return {(r['tcs'], r['slot']): r for r in records}

    now, old = keyed(current), keyed(previous)
    changed = []
    for key in sorted(now.keys() & old.keys()):
        fields = {}
        for name in ('msgid', 'address', 'data', 'status', 'enabled'):
            if now[key].get(name) != old[key].get(name):
                fields[name] = {'current': now[key].get(name),
                                'previous': old[key].get(name)}
        if fields:
            changed.append({'tcs': key[0], 'slot': key[1], 'changes': fields})
    return {
        'same_keys': len(now.keys() & old.keys()),
        'same_key_changed': len(changed),
        'same_key_unchanged': len(now.keys() & old.keys()) - len(changed),
        'current_only_slots': len(now.keys() - old.keys()),
        'previous_only_slots': len(old.keys() - now.keys()),
        'changed': changed,
        'proves_common_generation': False,
        'proves_ownership': False,
        'proves_quiescence': False,
        'interpretation': (
            'Slot-key differences describe retained words only. Missing slots '
            'and changed words do not identify writer, generation or quiescence.'
        ),
    }


def parse_log_line(match: re.Match, line_number: int) -> dict:
    item = match.groupdict()
    record = {'line': line_number, 'stage': int(item['stage']),
              'sample': int(item['sample']) if item['sample'] else 0,
              'seq': int(item['seq']) if item.get('seq') else None}
    for key in ('tcs', 'slot', 'enabled'):
        record[key] = int(item[key])
    for key in ('bcm', 'commit', 'valid', 'x', 'y'):
        record[key] = int(item[key]) if item[key] is not None else None
    for key in ('msgid', 'address', 'data', 'status'):
        record[key] = int(item[key], 16)
    if record['commit'] is None:
        record['commit'] = (record['data'] >> 30) & 1
        record['valid'] = (record['data'] >> 29) & 1
        record['x'] = (record['data'] >> 14) & VOTE_MASK
        record['y'] = record['data'] & VOTE_MASK
    return record


def classify(records: list[dict], directory: dict[int, dict],
             values: dict[str, dict]) -> dict:
    failed = set()
    warnings = set()
    decode_errors = set()
    unknown_addresses = sorted({
        r['address'] for r in records if r['address'] not in directory})

    tcs_ids = sorted({r['tcs'] for r in records})
    if len(tcs_ids) > 1:
        # rpmh_write_batch may split a request across TCSes; not a rejection.
        warnings.add('multiple_tcs')

    slots_by_tcs = {}
    for r in records:
        slots_by_tcs.setdefault(r['tcs'], []).append(r['slot'])
    for slots in slots_by_tcs.values():
        ordered = sorted(slots)
        if len(ordered) != len(set(ordered)):
            decode_errors.add('duplicate_slot')
        if ordered and ordered != list(range(ordered[0], ordered[-1] + 1)):
            # Retained history can be overwritten or partially sampled. Holes
            # alone do not prove that one generated batch was noncontiguous.
            warnings.add('noncontiguous_slots')

    names = {}
    duplicates = []
    for r in records:
        entry = directory.get(r['address'])
        r['name'] = entry['name'] if entry else None
        r['slave'] = entry.get('slave') if entry else None
        names.setdefault(r['name'], []).append(r['slot'])
    counts = Counter(r['name'] for r in records if r['name'])
    duplicates = sorted(name for name, count in counts.items() if count > 1)
    if duplicates:
        # A Linux bcm_voter commit_list contains each BCM at most once.
        failed.add('duplicate_resource')

    for r in records:
        decoded_valid = bool(r['data'] & VALID)
        expected_valid = bool(r['x'] or r['y'])
        if decoded_valid != bool(r['valid']) or decoded_valid != expected_valid:
            decode_errors.add('valid_vote_mismatch')
        if (r['data'] >> 30) & 1 != r['commit']:
            decode_errors.add('commit_bit_mismatch')
        if ((r['data'] >> 14) & VOTE_MASK) != r['x'] or (r['data'] & VOTE_MASK) != r['y']:
            decode_errors.add('vote_decode_mismatch')

    commit_responses = sorted({
        bool(r['msgid'] & RESP_REQ) for r in records if r['commit']})
    if len(commit_responses) > 1:
        # One generated bucket uses one tcs_wait mask for every VCD-final command.
        failed.add('mixed_commit_response')

    aux_unknown = set()
    aux_invalid = {}
    vcd_known = {}
    geometry = {}
    addresses_by_name = {}
    for r in records:
        if r['name']:
            addresses_by_name.setdefault(r['name'], set()).add(r['address'])
    for name in sorted(counts):
        value = values.get(name)
        reasons = []
        if not value:
            reasons.append('missing_name')
        else:
            if 'vcd' not in value or not isinstance(value['vcd'], int):
                reasons.append('missing_vcd')
            if 'address' not in value:
                reasons.append('missing_address')
            elif value['address'] not in addresses_by_name.get(name, set()):
                reasons.append('address_mismatch')
            expected_aux = value.get('aux_hex')
            if expected_aux is not None:
                try:
                    if not isinstance(expected_aux, str) or len(expected_aux) != 16:
                        raise ValueError
                    raw_bytes = bytes.fromhex(expected_aux)
                except ValueError:
                    reasons.append('aux_hex_invalid')
                else:
                    raw_unit = int.from_bytes(raw_bytes[:4], 'little')
                    raw_width = int.from_bytes(raw_bytes[4:6], 'little')
                    raw_vcd = raw_bytes[6]
                    for key, raw in (('unit', raw_unit), ('width', raw_width), ('vcd', raw_vcd)):
                        if key in value and value[key] != raw:
                            reasons.append(f'{key}_raw_mismatch')
        if reasons:
            aux_unknown.add(name)
            aux_invalid[name] = sorted(set(reasons))
            continue
        vcd_known[name] = value['vcd']
        geometry[name] = {
            'address': value['address'],
            'unit': value.get('unit'),
            'width': value.get('width'),
            'vcd': value.get('vcd'),
            'aux_hex': value.get('aux_hex'),
        }
    aux_unknown = sorted(aux_unknown)

    vcd_check = 'unknown'
    vcd_findings = []
    if not aux_unknown and not unknown_addresses:
        vcd_check = 'pass'
        # This checks only necessary ordering/final-commit conditions for one
        # sorted commit list. It cannot prove a common generation or ownership.
        previous_vcd = None
        seen_vcd = set()
        ordered_records = sorted(records, key=lambda item: (item['tcs'], item['slot']))
        for index, r in enumerate(ordered_records):
            vcd = vcd_known[r['name']]
            if previous_vcd is not None and vcd < previous_vcd:
                vcd_findings.append(f'slot{r["slot"]}:vcd_order')
                failed.add('vcd_order')
            if vcd in seen_vcd and vcd != previous_vcd:
                vcd_findings.append(f'slot{r["slot"]}:vcd_noncontiguous')
                failed.add('vcd_noncontiguous')
            next_record = ordered_records[index + 1] if index + 1 < len(ordered_records) else None
            final_of_vcd = next_record is None or vcd_known[next_record['name']] != vcd
            if final_of_vcd != bool(r['commit']):
                vcd_findings.append(f'slot{r["slot"]}:commit_boundary')
                failed.add('vcd_commit_boundary')
            seen_vcd.add(vcd)
            previous_vcd = vcd
        if vcd_findings:
            vcd_check = 'fail'

    if failed or decode_errors:
        hypothesis = 'rejected'
    elif vcd_check == 'unknown':
        hypothesis = 'unknown'
    elif vcd_check == 'fail':
        hypothesis = 'rejected'
    else:
        hypothesis = 'not_rejected'

    return {
        'record_count': len(records),
        'tcs_ids': tcs_ids,
        'slot_range': [min(r['slot'] for r in records), max(r['slot'] for r in records)]
                      if records else None,
        'unmapped_records': sum(r['name'] is None for r in records),
        'unknown_addresses': [f'0x{x:05x}' for x in unknown_addresses],
        'resource_slots': {name: slots for name, slots in sorted(
            (name, slots) for name, slots in names.items() if name)},
        'duplicate_resources': duplicates,
        'aux_known': geometry,
        'aux_unknown': aux_unknown,
        'aux_invalid': aux_invalid,
        'aux_provenance': {
            name: values[name].get('source', 'previously-saved-aux-json')
            for name in sorted(counts) if name in values and 'vcd' in values[name]
        },
        'same_session_aux': None,
        'aux_session_binding': ('not established by default; compare cycle.json UUIDs. '
                                'command-db geometry is stable input evidence, '
                                'not a current vote or generation proof'),
        'vcd_check': vcd_check,
        'vcd_findings': vcd_findings,
        'commit_records': sum(r['commit'] for r in records),
        'valid_records': sum(r['valid'] for r in records),
        'activity': {
            'enabled_records': sum(bool(r['enabled']) for r in records),
            'issued_status_records': sum(bool(r['status'] & ISSUED) for r in records),
            'complete_status_records': sum(bool(r['status'] & COMPLETE) for r in records),
            'nonzero_status_records': sum(bool(r['status']) for r in records),
        },
        'failed_conditions': sorted(failed),
        'layout_warnings': sorted(warnings),
        'decode_errors': sorted(decode_errors),
        'single_batch_hypothesis': hypothesis,
        'voter_scope': ('apps RSC DRV2 / one HLOS qcom,bcm-voter commit_list; '
                        'the separate display RSC@af20000 voter is outside this snapshot'),
        'freshness': 'unknown',
        'ownership': 'unknown',
        'complete_vcd_batch_proven': False,
        'aggregate_from_history': False,
        'echo_eligible': False,
        'command_generation': 'disabled; no sendable command list is emitted',
    }


def render_markdown(result: dict, source: str) -> str:
    lines = [
        '# route27：RSC 保留历史证据解码',
        '',
        f'- 输入：`{source}`',
        f'- CMD 记录：{result["record_count"]}；TCS：{result["tcs_ids"]}；slot 范围：{result["slot_range"]}',
        f'- 未映射地址：{result["unknown_addresses"] or "无"}',
        f'- 已有 aux/VCD：{sorted(result["aux_known"]) or "无"}',
        f'- 缺 aux/VCD：{result["aux_unknown"] or "无"}',
        f'- VCD 必要分组检查：`{result["vcd_check"]}`',
        f'- “当前槽位属于单一 Linux commit 列表”假设：**{result["single_batch_hypothesis"]}**',
        f'- 必要条件冲突：{result["failed_conditions"] or "无"}',
        f'- VCD 具体位置：{result.get("vcd_findings") or "无"}',
        f'- aux 与历史 session 相同：{result.get("same_session_aux")}；'
        '不同启动的 command-db 几何可作静态输入，但不是该历史提交的代次证据。',
        f'- 布局警告（不单独否定批次）：{result["layout_warnings"] or "无"}',
        f'- 解码错误：{result["decode_errors"] or "无"}',
        f'- 重复资源：{", ".join(result["duplicate_resources"]) or "无"}',
        '',
        '## 地址与槽位',
        '',
        '| 资源 | slots | aux/VCD |',
        '| --- | --- | --- |',
    ]
    for name, slots in result['resource_slots'].items():
        vcd = result['aux_known'].get(name, {}).get('vcd', 'unknown')
        lines.append(f'| {name} | {slots} | {vcd} |')
    if result.get('route29'):
        route29 = result['route29']
        summary = route29.get('summary') or {}
        config = route29.get('config') or {}
        lines += [
            '',
            '## route29 完整只读快照',
            '',
            f'- aux：{summary.get("aux_ok")}/{summary.get("aux_total")}；'
            f'db_rc={summary.get("db_rc")}，cfg_rc={summary.get("cfg_rc")}。',
            f'- TCS：states={len(route29.get("states") or [])}，'
            f'limit={summary.get("tcs_limit")}，records={summary.get("records")}，'
            f'read_failures={summary.get("read_failures")}。',
            f'- config：hw={config.get("hw", "unknown")}，'
            f'max_tcs={config.get("max_tcs", "unknown")}。',
            '- 每个 TCS 的 complete_mask 只来自实际 COMPLETE 位；'
            'enabled=0/activity=0 仅表示未使能，不证明 owner、安静或完成。',
            f'- 客户端请求：`{summary.get("client_requests")}`；'
            f'lock_unified={summary.get("lock_unified")}，'
            f'aggregate_from_history={summary.get("aggregate_from_history")}。',
        ]
    if result.get('slot_comparison'):
        comparison = result['slot_comparison']
        lines += [
            '',
            '## 与上一保留快照的槽位比较',
            '',
            f'- 共同键={comparison["same_keys"]}，变化={comparison["same_key_changed"]}，'
            f'未变={comparison["same_key_unchanged"]}；'
            f'仅本次={comparison["current_only_slots"]}，'
            f'仅上次={comparison["previous_only_slots"]}。',
            '- 这些差异只描述 `(tcs,slot)` 保留字，不证明共同代次、owner、'
            '当前有效请求或两次读取之间的完整变化集合。',
        ]
    if result.get('route28'):
        route28 = result['route28']
        series = route28.get('series') or {}
        summary = series.get('summary') or {}
        lines += [
            '',
            '## route28 只读补证',
            '',
            f'- aux 成功：{route28.get("aux_ok")}/{route28.get("aux_total")}；'
            f'失败项：{route28.get("aux_failed") or "无"}。',
            f'- 序列摘要：samples={summary.get("samples")}，'
            f'cmd_changes={summary.get("cmd_changes")}，'
            f'control_changes={summary.get("control_changes")}，'
            f'read_failures={summary.get("read_failures")}。',
            '- sample0 仅含非零 CMD 基线；后续只打印变化。'
            '因此它不是每轮完整 TCS 快照，不能把增量记录当成完整 commit_list，'
            '也不能据此证明采样之间静止、owner、代次或新鲜度。',
        ]
    lines += [
        '',
        '## 证据边界',
        '',
        f'- COMMIT={result["commit_records"]}，VALID={result["valid_records"]}；'
        f'enabled={result["activity"]["enabled_records"]}，'
        f'issued={result["activity"]["issued_status_records"]}，'
        f'complete={result["activity"]["complete_status_records"]}。',
        '- 重复 BCM 与同一批 COMMIT 响应位不一致，可否定“这些保留字构成单次 Linux bcm_voter 提交列表”的严格解释；'
        '这不等价于知道它们属于哪几次历史提交，也不证明 owner。',
        '- 缺 aux/VCD 时不推断 VCD 顺序或完整批次；即使必要条件通过，也不能证明共同提交代次、新鲜度或所有权。',
        '- 本报告不重建共享 voter 聚合，不生成可发送命令，不构成 echo 许可。',
        '',
        '## 下一轮最小补证',
        '',
        ('若继续只读上机，优先读取上表缺 aux 资源的 8 字节 aux（unit/width/vcd）。'
         if result['aux_unknown'] else
         '本轮无缺失 aux 读取建议；不要把已完成的 14 项 aux 再列为待补项。') +
        ' 对同一 ACTIVE TCS 做带读取序号的完整时间序列快照仍可增加新鲜度证据，'
        '但不要清除、触发或复用 TCS。统一客户端请求账本与 RSC 锁仍需单独设计。',
        '',
    ]
    return '\n'.join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--log', type=Path,
                        default=ROOT / 'logs/yudi-log-894B5342/kmsg-stream.txt')
    parser.add_argument('--directory', type=Path,
                        default=ROOT / 'logs/yudi-log-7EDD8F5B/cmd-db-directory.json')
    parser.add_argument('--values', type=Path,
                        default=ROOT / 'logs/yudi-log-88C492BC/cmd-db-values.json')
    parser.add_argument('--route28-log', type=Path,
                        help='optional route28 log; aux is merged and series is reported '
                             'separately, never classified as a complete historical batch')
    parser.add_argument('--route29-log', type=Path,
                        help='optional route29 complete snapshot; its aux/state is saved '
                             'separately and never treated as ownership proof')
    parser.add_argument('--compare-log', type=Path,
                        help='optional earlier CMD log for (tcs,slot) retained-word comparison')
    parser.add_argument('--output-dir', type=Path,
                        default=ROOT / 'logs/yudi-rsc-history-route27')
    args = parser.parse_args()
    records = parse_log(args.log)
    if not records:
        raise SystemExit('no rsc26 CMD records found; use --route28-log for route28 series')
    if args.route29_log:
        if ({r['stage'] for r in records} != {29} or
                {r.get('seq') for r in records} != {1}):
            raise SystemExit(
                'route29 main --log must contain exactly one snapshot stage=29 '
                'and seq=1; use --compare-log for an earlier separate log')
    else:
        if any(r['stage'] != 26 for r in records):
            raise SystemExit('main --log accepts route26b retained history unless '
                             '--route29-log is supplied; route28 increments use '
                             '--route28-log')
        if any(r.get('sample', 0) != 0 for r in records):
            raise SystemExit('route26 history unexpectedly contains sampled increments')
    values = load_values(args.values)
    route28 = None
    aux_rows = []
    directory = load_directory(args.directory)
    if args.route28_log:
        aux_rows = parse_aux(args.route28_log)
        directory_errors = validate_aux_against_directory(aux_rows, directory)
        if directory_errors:
            raise ValueError('route28 aux directory mismatch: ' +
                             ', '.join(directory_errors))
        values = merge_aux_values(values, aux_rows, source=str(args.route28_log))
        series = parse_series(args.route28_log)
        history_session = None
        if args.log.is_file():
            cycle = args.log.parent / 'cycle.json'
            if cycle.is_file():
                try:
                    history_session = json.loads(cycle.read_text())['header']['boot_session']
                except (OSError, ValueError, KeyError, TypeError):
                    history_session = None
        route28 = {
            'log': str(args.route28_log),
            'aux_total': len(aux_rows),
            'aux_ok': sum(row['ok'] for row in aux_rows),
            'aux_failed': [row['name'] for row in aux_rows if not row['ok']],
            'aux': aux_rows,
            'series': series,
            'directory_errors': directory_errors,
            'same_session_as_history': same_boot_session(
                args.route28_log.parent, history_session) if history_session else None,
        }
    route29 = None
    if args.route29_log:
        route29_rows = parse_aux(args.route29_log)
        directory_errors = validate_aux_against_directory(route29_rows, directory)
        if directory_errors:
            raise ValueError('route29 aux directory mismatch: ' +
                             ', '.join(directory_errors))
        if not all(row['ok'] for row in route29_rows):
            failed = [row['name'] for row in route29_rows if not row['ok']]
            raise ValueError('route29 aux invalid: ' + ', '.join(failed))
        values = merge_aux_values(values, route29_rows, source=str(args.route29_log))
        route29 = parse_stage29(args.route29_log)
        route29.update({
            'log': str(args.route29_log),
            'aux': route29_rows,
            'aux_total': len(route29_rows),
            'aux_ok': sum(row['ok'] for row in route29_rows),
            'directory_errors': directory_errors,
        })
    slot_comparison = None
    if args.compare_log:
        previous = [r for r in parse_log(args.compare_log) if r['stage'] in (26, 29)]
        if not previous:
            raise SystemExit('--compare-log contains no compatible CMD records')
        slot_comparison = compare_retained_records(records, previous)
    result = classify(records, directory, values)
    result['source_samples'] = [0]
    if route28 is not None:
        result['same_session_aux'] = route28['same_session_as_history']
    result['route28'] = route28
    result['route29'] = route29
    result['slot_comparison'] = slot_comparison
    result['sources'] = {
        'log': str(args.log),
        'directory': str(args.directory),
        'values': str(args.values),
        'route28_log': str(args.route28_log) if args.route28_log else None,
        'route29_log': str(args.route29_log) if args.route29_log else None,
        'compare_log': str(args.compare_log) if args.compare_log else None,
    }
    args.output_dir.mkdir(parents=True, exist_ok=True)
    json_path = args.output_dir / 'history-analysis.json'
    md_path = args.output_dir / 'report.md'
    values_path = args.output_dir / 'aux-values-merged.json'
    json_path.write_text(json.dumps(result, indent=2, sort_keys=True) + '\n')
    md_path.write_text(render_markdown(result, str(args.log)))
    values_path.write_text(json.dumps({
        'schema': 1,
        'source': 'offline merge; not hardware votes',
        'resources': values,
    }, indent=2, sort_keys=True) + '\n')
    print(json.dumps({
        'records': result['record_count'],
        'single_batch_hypothesis': result['single_batch_hypothesis'],
        'failed_conditions': result['failed_conditions'],
        'vcd_check': result['vcd_check'],
        'aux_unknown': result['aux_unknown'],
        'json': str(json_path),
        'report': str(md_path),
    }, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
