#!/usr/bin/env python3
"""Contract tests for the offline XNU ICC client inventory."""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "yudi_icc_client_audit", ROOT / "scripts/yudi_icc_client_audit.py")
assert SPEC and SPEC.loader
audit = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(audit)


class ClientAuditTests(unittest.TestCase):
    def test_real_icc_api_is_found_separately_from_model_comment(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "real.c"
            source.write_text(
                "int client(void) { return icc_set_bw(path, 1, 2); }\n")
            model = root / "model.h"
            model.write_text("/* no icc_set_bw call in this comment */\n")
            result = audit.search_sources(
                [root], {"icc_set_bw": __import__("re").compile(r"\bicc_set_bw\s*\(")})
            self.assertEqual(result["files_scanned"], 2)
            self.assertEqual(len(result["findings"]["icc_set_bw"]), 1)
            self.assertEqual(result["findings"]["icc_set_bw"][0]["line"], 1)

    def test_linked_send_symbol_is_not_a_gpu_call_or_runtime_client(self):
        result = audit.build_audit(
            ROOT / "build/yudi-gpu-clock-probe/candidate-route28d/kernel-symbols.txt")
        self.assertTrue(result["linked_route28d"]["yudi_icc_send_batch_symbol_present"])
        self.assertFalse(result["gpu_send_batch_calls"])
        self.assertFalse(result["provider_model_found_in_device_sources"])
        self.assertFalse(result["xnu_runtime_provider_enumeration_complete"])
        self.assertFalse(result["all_runtime_clients_complete"])
        self.assertGreaterEqual(len(result["keyboard_regulator_write_sites"]), 1)
        runtime = result["keyboard_runtime_route28d"]
        self.assertTrue(runtime["six_ldo_writes_acknowledged_with_status_00010101"])
        self.assertEqual(len(runtime["acknowledged_addresses"]), 6)
        self.assertFalse(result["lock_domain"]["unified_lock_observed_in_xnu"])
        self.assertIn("after stage29", runtime["timing"])
        categories = {client["id"] for client in result["clients"]}
        self.assertIn("keyboard-ldo12-ldo13-regulator", categories)
        self.assertIn("gpu-command-db-and-rsc-diagnostic", categories)

    def test_stock_fdt_separates_apps_and_display_rsc_wait_domains(self):
        path = ROOT / "logs/yudi-dram-20261203/runtime.dts"
        if not path.exists():
            self.skipTest("stock runtime DTS unavailable")
        voters = audit.parse_stock_voter_fdt(path)
        apps = voters["apps"]
        display = voters["display"]
        self.assertEqual(apps["base"], 0x17a00000)
        self.assertEqual(apps["drv_id"], 2)
        self.assertEqual(apps["tcs_offset"], 0xd00)
        self.assertEqual(apps["tcs_config"], [2, 3, 0, 2, 1, 2, 3, 0, 4, 1])
        self.assertEqual(apps["tcs_wait_mask"], 3)  # source default ACTIVE_ONLY
        self.assertEqual(apps["tcs_total"], 8)
        self.assertEqual(apps["tcs_groups"], {
            "active": {"type": 2, "count": 3, "offset": 0},
            "sleep": {"type": 0, "count": 2, "offset": 3},
            "wake": {"type": 1, "count": 2, "offset": 5},
            "control": {"type": 3, "count": 0, "offset": 7},
            "fast": {"type": 4, "count": 1, "offset": 7},
        })
        self.assertEqual(display["base"], 0xaf20000)
        self.assertEqual(display["drv_id"], 0)
        self.assertEqual(display["tcs_offset"], 0x1c00)
        self.assertEqual(display["tcs_config"], [2, 0, 0, 1, 1, 1, 3, 0, 4, 0])
        self.assertEqual(display["tcs_wait_mask"], 1)
        self.assertEqual(display["tcs_total"], 2)
        self.assertEqual(display["tcs_groups"], {
            "active": {"type": 2, "count": 0, "offset": 0},
            "sleep": {"type": 0, "count": 1, "offset": 0},
            "wake": {"type": 1, "count": 1, "offset": 1},
            "control": {"type": 3, "count": 0, "offset": 2},
            "fast": {"type": 4, "count": 0, "offset": 2},
        })
        self.assertEqual(display["phandle"], "0xa9")
        self.assertFalse(display["xnu_runtime_verified"])

    def test_committed_audit_has_scoped_absence_and_required_fields(self):
        path = ROOT / "scripts/data/yudi-xnu-icc-client-audit.json"
        if not path.exists():
            self.skipTest("audit JSON not generated yet")
        saved = json.loads(path.read_text())
        self.assertFalse(saved["all_runtime_clients_complete"])
        self.assertFalse(saved["floor_runtime_observed"])
        self.assertIn("absence_interpretation", saved)
        self.assertIn("client_id", saved["required_future_fields"])
        self.assertTrue(any("TCS words" in item for item in saved["forbidden_inference"]))


if __name__ == "__main__":
    unittest.main()
