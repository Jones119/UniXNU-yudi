#!/usr/bin/env python3
"""Offline contracts for apps/display RSC and shared-voter evidence boundaries."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DTS = ROOT / '.cache/firmware/yudi-stock/images/vendor-boot.dts'
KEYBOARD = ROOT / 'scripts/YudiKeyboardProbe.cpp'
MODEL_C = ROOT / 'scripts/yudi-gpu/yudi_voter_model.c'
MODEL_H = ROOT / 'scripts/yudi-gpu/yudi_voter_model.h'


def node(text: str, header: str) -> str:
    start = text.index(header)
    brace = text.index('{', start)
    depth = 0
    for pos in range(brace, len(text)):
        if text[pos] == '{':
            depth += 1
        elif text[pos] == '}':
            depth -= 1
            if depth == 0:
                return text[brace + 1:pos]
    raise AssertionError(f'unterminated node {header}')


class VoterTopologyTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = DTS.read_text()

    def test_gpu_path_and_virtual_mc_provider(self):
        gpu = node(self.text, 'qcom,kgsl-3d0@3d00000 {')
        self.assertIn('interconnects = <0x49 0x15 0x46 0x200>', gpu)
        gem = node(self.text, 'interconnect@19100000 {')
        mc = node(self.text, 'interconnect@1 {')
        self.assertIn('compatible = "qcom,waipio-gem_noc"', gem)
        self.assertIn('qcom,bcm-voters = <0xa8 0xa9>', gem)
        self.assertIn('compatible = "qcom,waipio-mc_virt"', mc)
        self.assertNotIn('reg =', mc)
        self.assertIn('qcom,bcm-voters = <0xa8 0xa9>', mc)

    def test_apps_and_display_are_distinct_voters_and_locks(self):
        apps_rsc = node(self.text, 'rsc@17a00000 {')
        apps_voter = node(apps_rsc, 'bcm_voter {')
        self.assertIn('phandle = <0xa8>', apps_voter)
        self.assertNotIn('qcom,tcs-wait', apps_voter)
        disp_rsc = node(self.text, 'rsc@af20000 {')
        disp_voter = node(disp_rsc, 'bcm_voter {')
        self.assertIn('label = "disp_rsc"', disp_rsc)
        self.assertIn('reg = <0xaf20000 0x10000>', disp_rsc)
        self.assertIn('qcom,tcs-offset = <0x1c00>', disp_rsc)
        self.assertIn('qcom,tcs-wait = <0x01>', disp_voter)
        self.assertIn('phandle = <0xa9>', disp_voter)
        # Separate platform devices imply separate voter mutexes in stock.
        # No XNU global lock exists yet; do not claim GPU/keyboard BCM locking.
        self.assertIn('YUDI_VM_SEND_ALLOWED = 0', MODEL_H.read_text())
        self.assertNotIn('YudiMmio', MODEL_H.read_text())
        self.assertNotIn('rpmh_write', MODEL_C.read_text())

    def test_keyboard_rsc_traffic_is_regulator_not_bcm_client(self):
        text = KEYBOARD.read_text()
        self.assertIn('kRscBase = 0x17a20000', text)
        self.assertIn('rpmhRegulatorWrite', text)
        self.assertIn('kLdo12Addr', text)
        self.assertIn('kLdo13Addr', text)
        for symbol in ('icc_set_bw', 'qcom_icc_bcm_voter_commit', 'sum_avg'):
            self.assertNotIn(symbol, text)

    def test_model_requires_explicit_complete_evidence_before_any_future_commit(self):
        header = MODEL_H.read_text()
        self.assertIn('client_id', header)
        self.assertIn('generation', header)
        self.assertIn('init_avg', header)
        self.assertIn('keepalive_early', header)
        self.assertIn('YUDI_VM_ERR_STALE', header)
        self.assertIn('YUDI_VM_ERR_OVERFLOW', header)
        # The command template is offline data, not a transport API.
        self.assertIn('int yudi_vm_batch', header)
        declarations = re.findall(r'^int\s+(yudi_vm_\w+)\s*\(', header, re.M)
        self.assertEqual(set(declarations), {
            'yudi_vm_init', 'yudi_vm_add_node', 'yudi_vm_add_bcm',
            'yudi_vm_add_bcm_scaled',
            'yudi_vm_request', 'yudi_vm_recompute', 'yudi_vm_touch_node',
            'yudi_vm_batch',
        })
        self.assertIn('void yudi_vm_clear_touched(YudiVmModel *)', header)


if __name__ == '__main__':
    unittest.main(verbosity=2)
