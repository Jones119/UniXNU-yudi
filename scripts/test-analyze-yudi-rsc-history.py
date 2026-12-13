#!/usr/bin/env python3
"""Tests for the route27 read-only RSC history evidence classifier."""
from pathlib import Path
import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'scripts/analyze-yudi-rsc-history.py'
SPEC = importlib.util.spec_from_file_location('analyze_yudi_rsc_history', SCRIPT)
analyzer = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(analyzer)


def resource(name, address, vcd=0):
    return {
        'slave': 5,
        'address': address,
        'name': name,
        'aux_bytes': 8,
        'vcd': vcd,
        'aux_hex': (0).to_bytes(4, 'little').hex()
                   + (0).to_bytes(2, 'little').hex()
                   + bytes([vcd, 0]).hex(),
    }


def record(slot, name, address, *, commit=0, response=0, valid=1,
           x=1, y=1, status=0, enabled=0, tcs=0):
    return {
        'tcs': tcs,
        'slot': slot,
        'msgid': 0x10008 | (0x100 if response else 0),
        'address': address,
        'data': (commit << 30) | (valid << 29) | (x << 14) | y,
        'status': status,
        'enabled': enabled,
        'commit': commit,
        'valid': valid,
        'x': x,
        'y': y,
        'name': name,
    }


class HistoryClassifierTests(unittest.TestCase):
    def setUp(self):
        self.resources = {
            'TST0': resource('TST0', 0x50000, 0),
            'TST1': resource('TST1', 0x50004, 1),
            'TST2': resource('TST2', 0x50008, 1),
        }
        self.directory = {
            addr: dict(name=name, slave=5, address=addr)
            for name, addr in ((r['name'], r['address']) for r in self.resources.values())
        }
        self.values = {name: dict(address=r['address'], vcd=r['vcd'],
                                  aux_hex=r['aux_hex'])
                       for name, r in self.resources.items()}

    def classify(self, records, directory=None, values=None):
        return analyzer.classify(
            records,
            self.directory if directory is None else directory,
            self.values if values is None else values,
        )

    def test_well_formed_vcd_batch_passes_necessary_conditions(self):
        records = [
            record(0, 'TST0', 0x50000, commit=1, response=1),
            record(1, 'TST1', 0x50004, commit=0, response=0),
            record(2, 'TST2', 0x50008, commit=1, response=1),
        ]
        result = self.classify(records)
        self.assertEqual(result['vcd_check'], 'pass')
        self.assertEqual(result['single_batch_hypothesis'], 'not_rejected')
        self.assertEqual(result['failed_conditions'], [])
        self.assertFalse(result['echo_eligible'])

    def test_same_vcd_commit_marks_only_the_final_resource(self):
        records = [
            record(0, 'TST0', 0x50000, commit=1, response=1),
            # TST1/TST2 share VCD1: slot1 must not commit and slot2 must.
            record(1, 'TST1', 0x50004, commit=1, response=1),
            record(2, 'TST2', 0x50008, commit=0, response=0),
        ]
        result = self.classify(records)
        self.assertEqual(result['vcd_check'], 'fail')
        self.assertIn('vcd_commit_boundary', result['failed_conditions'])
        self.assertIn('slot1:commit_boundary', result['vcd_findings'])
        self.assertIn('slot2:commit_boundary', result['vcd_findings'])
        self.assertEqual(result['single_batch_hypothesis'], 'rejected')

    def test_duplicate_bcm_rejects_single_commit_list(self):
        records = [
            record(0, 'TST0', 0x50000, commit=1, response=1),
            record(1, 'TST0', 0x50000, commit=1, response=1),
        ]
        result = self.classify(records)
        self.assertIn('duplicate_resource', result['failed_conditions'])
        self.assertEqual(result['single_batch_hypothesis'], 'rejected')
        self.assertIn('TST0', result['duplicate_resources'])

    def test_mixed_commit_response_bits_reject_one_generated_bucket(self):
        records = [
            record(0, 'TST0', 0x50000, commit=1, response=1),
            record(1, 'TST1', 0x50004, commit=1, response=0),
        ]
        result = self.classify(records)
        self.assertIn('mixed_commit_response', result['failed_conditions'])
        self.assertEqual(result['single_batch_hypothesis'], 'rejected')

    def test_missing_vcd_is_unknown_not_a_grouping_pass(self):
        del self.values['TST1']
        records = [
            record(0, 'TST0', 0x50000, commit=1, response=1),
            record(1, 'TST1', 0x50004, commit=1, response=1),
        ]
        result = self.classify(records)
        self.assertEqual(result['vcd_check'], 'unknown')
        self.assertIn('TST1', result['aux_unknown'])
        self.assertEqual(result['single_batch_hypothesis'], 'unknown')
        self.assertFalse(result['echo_eligible'])

    def test_unknown_address_and_valid_bit_mismatch_are_distinct_findings(self):
        records = [
            record(0, 'WHAT', 0x5ffff, valid=0, x=1, y=1),
            record(2, 'TST1', 0x50004),
            record(0, 'TST2', 0x50008, tcs=1),
        ]
        result = self.classify(records)
        self.assertIn('noncontiguous_slots', result['layout_warnings'])
        self.assertIn('multiple_tcs', result['layout_warnings'])
        self.assertIn('valid_vote_mismatch', result['decode_errors'])
        self.assertNotIn('unknown_address', result['failed_conditions'])
        self.assertIn('0x5ffff', result['unknown_addresses'])
        self.assertEqual(result['vcd_check'], 'unknown')

    def test_enabled_or_issued_record_is_not_freshness_proof(self):
        records = [record(0, 'TST0', 0x50000, status=0x100, enabled=1)]
        result = self.classify(records)
        self.assertEqual(result['activity']['enabled_records'], 1)
        self.assertEqual(result['activity']['issued_status_records'], 1)
        self.assertEqual(result['freshness'], 'unknown')

    def test_rsc28_sample_lines_parse_without_inline_vcd_fields(self):
        line = ('[  100.0]: yudi-gpuclk: rsc28 cmd sample=3 tcs=1 slot=4 '
                'msgid=00010108 addr=00050010 data=60000001 status=00000000 '
                'enabled=0 changed=1 history_unknown=1')
        path = Path(self._testMethodName + '.log')
        try:
            path.write_text(line)
            rows = analyzer.parse_log(path)
        finally:
            path.unlink()
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]['sample'], 3)
        self.assertEqual(rows[0]['tcs'], 1)
        self.assertEqual(rows[0]['commit'], 1)
        self.assertEqual(rows[0]['valid'], 1)
        self.assertEqual(rows[0]['y'], 1)

    def test_route28_aux_decodes_raw_and_rejects_failed_lookup(self):
        text = (
            '[ 10.0]: yudi-gpuclk: rsc28 aux[7] SN0 db_rc=0 lookup_rc=0 '
            'decode_rc=0 slave=5 addr=050010 len=8 unit=3200000 width=16 '
            'vcd=2 reserved=0 raw=00d4300010000200\n'
            '[ 10.1]: yudi-gpuclk: rsc28 aux[8] SN1 db_rc=0 lookup_rc=-1 '
            'decode_rc=-1 slave=0 addr=00000 len=0 unit=0 width=0 vcd=0 '
            'reserved=0 raw=unavailable\n')
        text += 'rsc28 aux[9] truncated garbage\n'
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'route28.log'
            path.write_text(text)
            rows = analyzer.parse_aux(path)
        self.assertEqual(len(rows), 3)
        self.assertFalse(rows[2]['ok'])
        self.assertEqual(rows[2]['error'], 'malformed')
        self.assertTrue(rows[0]['ok'])
        self.assertEqual(rows[0]['name'], 'SN0')
        self.assertEqual(rows[0]['address'], 0x50010)
        self.assertEqual(rows[0]['aux_hex'], '00d4300010000200')
        self.assertEqual(rows[0]['vcd'], 2)
        self.assertFalse(rows[1]['ok'])
        self.assertIsNone(rows[1]['aux_hex'])

    def test_route28_aux_accepts_timestamped_continuation_line(self):
        text = (
            '[ 10.0]: yudi-gpuclk: rsc28 aux[7] SN0 db_rc=0 lookup_rc=0 '
            'decode_rc=0 slave=5 addr=050010 len=8 unit=3200000 width=16 '
            'vcd=2 reserved=0 raw=\n'
            '[ 10.1]: yudi-gpuclk: 00d4300010000200\n')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'route28.log'
            path.write_text(text)
            rows = analyzer.parse_aux(path)
        self.assertEqual(len(rows), 1)
        self.assertTrue(rows[0]['ok'])
        self.assertEqual(rows[0]['aux_hex'], '00d4300010000200')

    def test_route28_aux_merge_validates_raw_fields_and_conflicts(self):
        values = {}
        row = {
            'ok': True, 'name': 'SN0', 'slave': 5, 'address': 0x50010,
            'aux_bytes': 8, 'unit': 3200000, 'width': 16, 'vcd': 2,
            'reserved': 0, 'aux_hex': '00d4300010000200',
        }
        merged = analyzer.merge_aux_values(values, [row], source='route28-test')
        self.assertEqual(merged['SN0']['vcd'], 2)
        self.assertEqual(merged['SN0']['aux_hex'], '00d4300010000200')
        self.assertEqual(merged['SN0']['source'], 'route28-test')
        with self.assertRaises(ValueError):
            analyzer.merge_aux_values(values, [dict(row, vcd=3)], source='bad')
        with self.assertRaises(ValueError):
            analyzer.merge_aux_values({}, [dict(row, unit=1)], source='bad')

    def test_route28_aux_crosschecks_directory_and_session_uuid(self):
        directory = {0x50010: {'name': 'SN0', 'slave': 5}}
        row = {
            'ok': True, 'name': 'SN0', 'slave': 5, 'address': 0x50010,
            'aux_bytes': 8, 'unit': 1, 'width': 1, 'vcd': 0,
            'reserved': 0, 'aux_hex': '0100000001000000',
        }
        self.assertEqual(analyzer.validate_aux_against_directory([row], directory), [])
        bad = dict(row, address=0x5ffff)
        errors = analyzer.validate_aux_against_directory([bad], directory)
        self.assertEqual(errors, ['SN0:address_not_in_directory'])
        mismatch = dict(row, slave=4)
        self.assertEqual(analyzer.validate_aux_against_directory([mismatch], directory),
                         ['SN0:slave_mismatch'])
        self.assertTrue(analyzer.same_boot_session(
            ROOT / 'logs/yudi-log-894B5342', '894B5342-16E0-4F18-AFE7-21AC89D6B114'))
        with tempfile.TemporaryDirectory() as tmp:
            self.assertIsNone(analyzer.same_boot_session(
                Path(tmp), '894B5342-16E0-4F18-AFE7-21AC89D6B114'))
        self.assertFalse(analyzer.same_boot_session(
            ROOT / 'logs/yudi-log-894B5342',
            '7EDD8F5B-36B0-4D29-94AB-F58CA24ECBF6'))

    def test_route28_series_keeps_baseline_and_increment_separate(self):
        text = (
            'rsc28 cmd sample=0 tcs=0 slot=0 msgid=00010108 addr=00050000 '
            'data=60000001 status=00000000 enabled=0 changed=0\n'
            'rsc28 cmd sample=1 tcs=0 slot=0 msgid=00010108 addr=00050000 '
            'data=60000002 status=00000000 enabled=0 changed=1\n'
            'rsc28 tcs-state sample=1 tcs=0 control=00000000 status=00000001 '
            'enabled=00000000 wait=00000000 irq=00000000 changed=1\n'
            'rsc28 sample=0 nonzero=1 cmd_changes=0 control_changes=0 read_failures=0\n'
            'rsc28 sample=1 nonzero=1 cmd_changes=1 control_changes=1 read_failures=0\n'
            'rsc28 summary scan=done samples=12 tcs=3 nonzero_word_observations=2 '
            'cmd_changes=1 control_changes=1 read_failures=0 '
            'aggregate_from_history=0 echo_eligible=0 ownership=unknown generation=unknown\n')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'route28.log'
            path.write_text(text)
            series = analyzer.parse_series(path)
        self.assertEqual(series['summary']['samples'], 12)
        self.assertEqual(series['summary']['cmd_changes'], 1)
        self.assertEqual(series['summary']['read_failures'], 0)
        self.assertEqual(series['samples'][1]['control_changes'], 1)
        self.assertEqual(series['samples'][1]['read_failures'], 0)
        self.assertEqual(series['samples'][1]['read_failure_scope'],
                         'legacy_cumulative')
        self.assertEqual(len(series['command_changes']), 1)
        self.assertEqual(series['observation_mode'],
                         'sample0_nonzero_baseline_then_changes_only')
        self.assertFalse(series['complete_tcs_snapshots'])

    def test_route28b_distinguishes_delta_and_cumulative_read_failures(self):
        text = (
            'rsc28 sample=0 nonzero=0 cmd_changes=0 control_changes=0 '
            'read_failures=1 cumulative_read_failures=1\n'
            'rsc28 sample=1 nonzero=0 cmd_changes=0 control_changes=0 '
            'read_failures=2 cumulative_read_failures=3\n')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'route28b.log'
            path.write_text(text)
            series = analyzer.parse_series(path)
        self.assertEqual(series['samples'][0]['read_failures'], 1)
        self.assertEqual(series['samples'][0]['cumulative_read_failures'], 1)
        self.assertEqual(series['samples'][1]['read_failures'], 2)
        self.assertEqual(series['samples'][1]['cumulative_read_failures'], 3)
        self.assertEqual(series['read_failure_scope'], 'delta_and_cumulative')

    def test_aux_address_mismatch_and_missing_vcd_are_unknown_not_pass(self):
        records = [{
            'line': 1, 'stage': 26, 'sample': 0, 'tcs': 0, 'slot': 0,
            'enabled': 0, 'bcm': 1, 'commit': 1, 'valid': 1,
            'x': 1, 'y': 1, 'msgid': 0x10108, 'address': 0x50010,
            'data': (1 << 30) | (1 << 29) | (1 << 14) | 1, 'status': 0,
        }]
        directory = {0x50010: {'name': 'SN0', 'slave': 5}}
        wrong = {'SN0': {'address': 0x5ffff, 'vcd': 2}}
        result = analyzer.classify(records, directory, wrong)
        self.assertIn('SN0', result['aux_unknown'])
        self.assertIn('address_mismatch', result['aux_invalid']['SN0'])
        self.assertEqual(result['vcd_check'], 'unknown')
        incomplete = {'SN0': {'address': 0x50010}}
        result = analyzer.classify(records, directory, incomplete)
        self.assertIn('missing_vcd', result['aux_invalid']['SN0'])
        self.assertEqual(result['vcd_check'], 'unknown')
        malformed_hex = {'SN0': {'address': 0x50010, 'vcd': 2,
                                 'aux_hex': 'short'}}
        result = analyzer.classify(records, directory, malformed_hex)
        self.assertIn('aux_hex_invalid', result['aux_invalid']['SN0'])
        self.assertEqual(result['vcd_check'], 'unknown')

    def test_route28_aux_completes_real_route26_vcd_check(self):
        directory = analyzer.load_directory(
            ROOT / 'logs/yudi-log-7EDD8F5B/cmd-db-directory.json')
        values = analyzer.load_values(
            ROOT / 'logs/yudi-log-88C492BC/cmd-db-values.json')
        # Synthetic route28 observations use the real addresses and unique VCD
        # ordering only to test merging, not to assert hardware geometry.
        rows = []
        for index, name in enumerate(analyzer.REAL_ROUTE26_AUX_MISSING):
            entry = next(e for e in directory.values() if e['name'] == name)
            row = {
                'ok': True, 'name': name, 'slave': entry['slave'],
                'address': entry['address'], 'aux_bytes': 8,
                'unit': 1, 'width': 1, 'vcd': index, 'reserved': 0,
                'aux_hex': '010000000100%02x00' % index,
            }
            rows.append(row)
        merged = analyzer.merge_aux_values(values, rows, source='synthetic')
        records = analyzer.parse_log(
            ROOT / 'logs/yudi-log-894B5342/kmsg-stream.txt')
        result = self.classify(records, directory, merged)
        self.assertEqual(result['aux_unknown'], [])
        self.assertIn('vcd_check', result)
        self.assertEqual(result['aux_provenance']['SN0'], 'synthetic')
        self.assertIsNone(result['same_session_aux'])

    def test_cli_merges_route28_aux_and_series_without_overwriting_history(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            history = tmp_path / 'history.log'
            history.write_text(
                'rsc26 cmd tcs=0 slot=0 msgid=00010108 addr=00050010 '
                'data=613c44f0 status=00000000 enabled=0 bcm=1 commit=1 '
                'valid=1 x=1265 y=1264 history_unknown=1\n')
            route28 = tmp_path / 'route28.log'
            route28.write_text(
                'rsc28 aux[7] SN0 db_rc=0 lookup_rc=0 decode_rc=0 slave=5 '
                'addr=050010 len=8 unit=3200000 width=16 vcd=2 reserved=0 '
                'raw=00d4300010000200\n'
                'rsc28 cmd sample=0 tcs=0 slot=0 msgid=00010008 addr=00050010 '
                'data=60000001 status=00000000 enabled=0 changed=0\n'
                'rsc28 summary scan=done samples=12 tcs=3 '
                'nonzero_word_observations=1 cmd_changes=0 control_changes=0 '
                'read_failures=0 aggregate_from_history=0 echo_eligible=0 '
                'ownership=unknown generation=unknown\n')
            directory = tmp_path / 'directory.json'
            directory.write_text(json.dumps({'entries': [
                {'name': 'SN0', 'slave': 5, 'address': 0x50010},
            ]}))
            values = tmp_path / 'values.json'
            values.write_text(json.dumps({'resources': {}}))
            output = tmp_path / 'out'
            proc = subprocess.run([
                sys.executable, str(SCRIPT), '--log', str(history),
                '--route28-log', str(route28), '--directory', str(directory),
                '--values', str(values), '--output-dir', str(output),
            ], text=True, capture_output=True, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            result = json.loads((output / 'history-analysis.json').read_text())
            self.assertEqual(result['record_count'], 1)
            self.assertEqual(result['aux_unknown'], [])
            self.assertEqual(result['aux_provenance']['SN0'], str(route28))
            self.assertEqual(result['route28']['aux_ok'], 1)
            merged_values = json.loads((output / 'aux-values-merged.json').read_text())
            self.assertEqual(merged_values['resources']['SN0']['vcd'], 2)
            self.assertEqual(merged_values['resources']['SN0']['source'], str(route28))
            self.assertEqual(result['route28']['series']['summary']['read_failures'], 0)
            self.assertFalse(result['route28']['series']['complete_tcs_snapshots'])
            report = (output / 'report.md').read_text()
            self.assertIn('route28 只读补证', report)
            self.assertIn('sample0', report)
            self.assertIn('本轮无缺失 aux 读取建议', report)

    def test_cli_route29_snapshot_and_comparison_report(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            route29 = tmp_path / 'route29.log'
            route29.write_text(
                'rsc29 aux[0] TST0 db_rc=0 lookup_rc=0 decode_rc=0 slave=5 '
                'addr=50000 len=8 unit=1 width=1 vcd=0 reserved=0 '
                'raw=0100000001000000\n'
                'rsc29 cmd seq=1 tcs=0 slot=0 msgid=00010108 addr=00050000 '
                'data=60000001 status=00000000 enabled=0\n'
                'rsc29 state seq=1 tcs=0 control=00000000 status=00000001 '
                'enabled=00000000 wait=00000000 irq=00000000 complete_mask=0000 '
                'activity=0 completion=0 ownership=unknown freshness=read_snapshot_only\n'
                'rsc29 summary aux_ok=1/1 db_rc=0 cfg_rc=0 tcs_limit=8 records=1 '
                'read_failures=0 ownership=unknown generation=unknown lock_unified=0 '
                'aggregate_from_history=0 client_requests=unavailable rpmh_writes=0\n')
            old = tmp_path / 'old.log'
            old.write_text(
                'rsc26 cmd tcs=0 slot=0 msgid=00010108 addr=00050000 '
                'data=60000002 status=00000000 enabled=0\n')
            directory = tmp_path / 'directory.json'
            directory.write_text(json.dumps({'entries': [
                {'name': 'TST0', 'slave': 5, 'address': 0x50000},
            ]}))
            values = tmp_path / 'values.json'
            values.write_text(json.dumps({'resources': {}}))
            output = tmp_path / 'out'
            proc = subprocess.run([
                sys.executable, str(SCRIPT), '--log', str(route29),
                '--route29-log', str(route29), '--compare-log', str(old),
                '--directory', str(directory), '--values', str(values),
                '--output-dir', str(output),
            ], text=True, capture_output=True, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            result = json.loads((output / 'history-analysis.json').read_text())
            self.assertEqual(result['route29']['summary']['aux_ok'], 1)
            self.assertEqual(result['slot_comparison']['same_key_changed'], 1)
            self.assertFalse(result['echo_eligible'])
            self.assertIn('route29 完整只读快照', (output / 'report.md').read_text())

    def test_cli_rejects_mixed_stage_or_sequence_snapshots(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            log = root / 'mixed.log'
            log.write_text(
                'rsc26 cmd tcs=0 slot=0 msgid=1 addr=00050000 data=60000001 '
                'status=0 enabled=0\n'
                'rsc29 cmd seq=1 tcs=0 slot=1 msgid=1 addr=00050004 '
                'data=60000001 status=0 enabled=0\n'
                'rsc29 cmd seq=2 tcs=0 slot=2 msgid=1 addr=00050008 '
                'data=60000001 status=0 enabled=0\n')
            directory = root / 'directory.json'
            directory.write_text(json.dumps({'entries': [
                {'name': 'TST0', 'slave': 5, 'address': 0x50000},
                {'name': 'TST1', 'slave': 5, 'address': 0x50004},
                {'name': 'TST2', 'slave': 5, 'address': 0x50008},
            ]}))
            values = root / 'values.json'
            values.write_text(json.dumps({'resources': {}}))
            proc = subprocess.run([
                sys.executable, str(SCRIPT), '--log', str(log),
                '--route29-log', str(log), '--directory', str(directory),
                '--values', str(values), '--output-dir', str(root / 'out'),
            ], text=True, capture_output=True, check=False)
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn('exactly one snapshot stage', proc.stderr)

    def test_next_step_does_not_repeat_completed_aux_collection(self):
        result = {
            'record_count': 1, 'tcs_ids': [0], 'slot_range': [0],
            'unknown_addresses': [], 'aux_known': {'SN0': {'vcd': 3}},
            'aux_unknown': [], 'vcd_check': 'pass', 'vcd_findings': [],
            'commit_records': 0, 'valid_records': 1,
            'activity': {'enabled_records': 0, 'issued_status_records': 0,
                         'complete_status_records': 0, 'nonzero_status_records': 0},
            'duplicate_resources': [], 'failed_conditions': [],
            'layout_warnings': [], 'decode_errors': [],
            'single_batch_hypothesis': 'not_rejected',
            'resource_slots': {'SN0': [0]}, 'echo_eligible': False,
            'aggregate_from_history': False,
        }
        report = analyzer.render_markdown(result, 'synthetic')
        self.assertIn('本轮无缺失 aux 读取建议', report)
        self.assertNotIn('优先读取上表缺 aux 资源', report)
        result['aux_unknown'] = ['SN1']
        report = analyzer.render_markdown(result, 'synthetic')
        self.assertIn('优先读取上表缺 aux 资源', report)

    def test_route29_cmd_aux_state_and_summary_parse(self):
        text = (
            '[ 207.169712]: yudi-gpuclk: rsc29 aux[3] CO0 db_rc=0 lookup_rc=0 '
            'decode_rc=0 slave=5 addr=50050 len=8 unit=2740000 width=64 vcd=9 '
            'reserved=0 raw=20cf290040000900\n'
            '[ 207.936399]: yudi-gpuclk: rsc29 cmd seq=1 tcs=0 slot=0 '
            'msgid=00010108 addr=00050000 data=61ec66d0 status=00000000 enabled=0\n'
            '[ 208.603330]: yudi-gpuclk: rsc29 state seq=1 tcs=0 control=00000000 '
            'status=00000001 enabled=00000000 wait=00000000 irq=00000000 '
            'complete_mask=0000 activity=0 completion=0 ownership=unknown '
            'freshness=read_snapshot_only\n'
            '[ 209.485226]: yudi-gpuclk: rsc29 summary aux_ok=18/18 db_rc=0 '
            'cfg_rc=0 tcs_limit=8 records=16 read_failures=0 ownership=unknown '
            'generation=unknown lock_unified=0 aggregate_from_history=0 '
            'client_requests=not_available_in_xnu_provider_model rpmh_writes=0\n')
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'route29.log'
            path.write_text(text)
            commands = analyzer.parse_log(path)
            snapshot = analyzer.parse_stage29(path)
            aux = analyzer.parse_aux(path)
        self.assertEqual(commands[0]['stage'], 29)
        self.assertEqual(commands[0]['seq'], 1)
        self.assertEqual(commands[0]['tcs'], 0)
        self.assertEqual(aux[0]['name'], 'CO0')
        self.assertEqual(aux[0]['aux_hex'], '20cf290040000900')
        self.assertEqual(snapshot['states'][0]['complete_mask'], 0)
        self.assertEqual(snapshot['states'][0]['freshness'], 'read_snapshot_only')
        self.assertEqual(snapshot['summary']['aux_ok'], 18)
        self.assertEqual(snapshot['summary']['client_requests'],
                         'not_available_in_xnu_provider_model')

    def test_real_route29_snapshot_has_complete_mapping_but_not_one_batch(self):
        path = ROOT / 'logs/yudi-log-22743C62/kmsg-stream.txt'
        if not path.is_file():
            self.skipTest('route28d runtime log unavailable')
        directory = analyzer.load_directory(
            ROOT / 'logs/yudi-log-7EDD8F5B/cmd-db-directory.json')
        snapshot = analyzer.parse_stage29(path)
        rows = analyzer.parse_aux(path)
        self.assertEqual(len(rows), 18)
        self.assertTrue(all(row['ok'] for row in rows))
        self.assertEqual(len(snapshot['states']), 8)
        self.assertEqual(snapshot['summary']['read_failures'], 0)
        values = analyzer.merge_aux_values({}, rows, source=str(path))
        records = analyzer.parse_log(path)
        result = analyzer.classify(records, directory, values)
        self.assertEqual(result['record_count'], 16)
        self.assertEqual(result['aux_unknown'], [])
        self.assertEqual(result['unknown_addresses'], [])
        self.assertIn('SN0', result['duplicate_resources'])
        self.assertIn('CN0', result['duplicate_resources'])
        self.assertEqual(result['vcd_check'], 'fail')
        self.assertEqual(result['single_batch_hypothesis'], 'rejected')
        self.assertFalse(result['echo_eligible'])
        self.assertFalse(result['aggregate_from_history'])

    def test_route29_comparison_reports_changed_retained_words_not_ownership(self):
        current = [
            {'tcs': 0, 'slot': 0, 'msgid': 1, 'address': 0x50000,
             'data': 2, 'status': 0, 'enabled': 0},
            {'tcs': 0, 'slot': 1, 'msgid': 1, 'address': 0x50004,
             'data': 3, 'status': 0, 'enabled': 0},
        ]
        previous = [
            {'tcs': 0, 'slot': 0, 'msgid': 1, 'address': 0x50000,
             'data': 1, 'status': 0, 'enabled': 0},
            {'tcs': 0, 'slot': 2, 'msgid': 1, 'address': 0x50008,
             'data': 3, 'status': 0, 'enabled': 0},
        ]
        compare = analyzer.compare_retained_records(current, previous)
        self.assertEqual(compare['same_key_changed'], 1)
        self.assertEqual(compare['same_key_unchanged'], 0)
        self.assertEqual(compare['current_only_slots'], 1)
        self.assertEqual(compare['previous_only_slots'], 1)
        self.assertFalse(compare['proves_common_generation'])

    def test_real_route26b_history(self):
        directory = analyzer.load_directory(
            ROOT / 'logs/yudi-log-7EDD8F5B/cmd-db-directory.json')
        values = analyzer.load_values(
            ROOT / 'logs/yudi-log-88C492BC/cmd-db-values.json')
        records = analyzer.parse_log(
            ROOT / 'logs/yudi-log-894B5342/kmsg-stream.txt')
        result = self.classify(records, directory, values)
        self.assertEqual(len(records), 16)
        self.assertEqual(result['record_count'], 16)
        self.assertEqual(result['unmapped_records'], 0)
        self.assertEqual(result['slot_range'], [0, 15])
        self.assertIn('SN0', result['duplicate_resources'])
        self.assertIn('CN0', result['duplicate_resources'])
        self.assertIn('duplicate_resource', result['failed_conditions'])
        self.assertIn('mixed_commit_response', result['failed_conditions'])
        self.assertEqual(result['vcd_check'], 'unknown')
        self.assertEqual(result['single_batch_hypothesis'], 'rejected')
        self.assertFalse(result['aggregate_from_history'])
        self.assertFalse(result['echo_eligible'])
        self.assertNotIn('commands', result)
        self.assertGreater(len(result['aux_unknown']), 0)


if __name__ == '__main__':
    unittest.main()
