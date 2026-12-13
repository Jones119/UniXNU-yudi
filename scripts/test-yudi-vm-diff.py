#!/usr/bin/env python3
"""Differential tests: independent Python aggregation oracle vs real C model."""
from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


topo = load("yudi_gpu_icc_topology", ROOT / "scripts/yudi_gpu_icc_topology.py")
oracle = load("yudi_vm_oracle", ROOT / "scripts/yudi_vm_oracle.py")


class VmDifferentialTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="yudi-vm-diff-")
        if os.environ.get("YUDI_VM_FIXTURE"):
            cls.binary = Path(os.environ["YUDI_VM_FIXTURE"])
        else:
            cls.binary = Path(cls.tmp.name) / "fixture"
            source_dir = ROOT / "scripts/yudi-gpu"
            subprocess.run([
                "clang", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                "-I", str(source_dir),
                str(source_dir / "test_yudi_vm_fixture.c"),
                str(source_dir / "yudi_provider_ledger.c"),
                str(source_dir / "yudi_voter_model.c"),
                "-o", str(cls.binary),
            ], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_c(self, fixture: dict, requests: list[dict], *, init: int = 0,
              sync_state: bool = False):
        lines = []
        for node in fixture["nodes"]:
            lines.append(json.dumps(dict(op="node", **node)))
        for bcm in fixture["bcms"]:
            lines.append(json.dumps(dict(op="bcm", **bcm)))
        for request in requests:
            lines.append(json.dumps(dict(op="request", **request)))
        if sync_state:
            lines.append(json.dumps({"op": "sync_state"}))
        lines.append(json.dumps({"op": "recompute", "init": init}))
        lines.append(json.dumps({"op": "dump"}))
        proc = subprocess.run([str(self.binary)], input="\n".join(lines) + "\n",
                              text=True, capture_output=True, check=False)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return json.loads(proc.stdout)

    def assert_matches(self, fixture, requests, *, init=0, sync_state=False):
        expected = oracle.recompute(fixture, requests, init=init,
                                    synced_state=int(sync_state))
        actual = self.run_c(fixture, requests, init=init,
                            sync_state=sync_state)
        self.assertEqual(actual["nodes"], expected["nodes"])
        self.assertEqual(actual["bcms"], expected["bcms"])
        self.assertEqual(actual["failed_generation"], 0)

    def mini_fixture(self):
        result = topo.extract(
            (ROOT / "scripts/test-yudi-gpu-icc-topology.py").read_text().split(
                'MINI_SOURCE = r"""', 1)[1].split('"""', 1)[0],
            (ROOT / "scripts/test-yudi-gpu-icc-topology.py").read_text().split(
                'MINI_IDS = r"""', 1)[1].split('"""', 1)[0],
        )
        topo.attach_aux(result, {
            "SH0": {"address": 0x50004, "unit": 4200000, "width": 64, "vcd": 1},
            "MC0": {"address": 0x50000, "unit": 3200000, "width": 16, "vcd": 0},
            "ACV": {"address": 0x50058, "unit": 1, "width": 0, "vcd": 11},
        })
        return result

    def test_mini_tags_floors_keepalive_and_generation_differential(self):
        result = self.mini_fixture()
        fixture = topo.c_model_fixture(result, voter_index=0)
        requests = [
            {"client_id": 0, "node_id": 565, "generation": 1, "tag": 1,
             "avg_kbps": 120000, "peak_kbps": 781250},
            {"client_id": 1, "node_id": 565, "generation": 2, "tag": 9,
             "avg_kbps": 300000, "peak_kbps": 900000},
            {"client_id": 2, "node_id": 512, "generation": 1, "tag": 0,
             "avg_kbps": 2000, "peak_kbps": 781250},
        ]
        self.assert_matches(fixture, requests)
        # Same client/node generation replacement, not an additional sum term.
        requests.append({"client_id": 0, "node_id": 565, "generation": 2,
                         "tag": 3, "avg_kbps": 1000, "peak_kbps": 2000})
        self.assert_matches(fixture, requests)
        self.assert_matches(fixture, [], init=1)
        fixture["nodes"][0]["init_avg"] = 140000
        fixture["nodes"][0]["init_peak"] = 200000
        self.assert_matches(fixture, requests)
        self.assert_matches(fixture, requests, sync_state=True)

    def test_full_apps_and_display_models_are_independent(self):
        archived = ROOT / "scripts/data/yudi-gpu-waipio-icc-topology.json"
        result = json.loads(archived.read_text())
        apps = topo.c_model_fixture(result, voter_index=0)
        display = topo.c_model_fixture(result, voter_index=1)
        self.assertEqual((apps["node_count"], apps["bcm_count"]), (150, 18))
        self.assertEqual(display["bcm_count"], 6)

        requests = []
        for client in range(4):
            for index, node in enumerate(apps["nodes"]):
                requests.append({
                    "client_id": client,
                    "node_id": node["node_id"],
                    "generation": 1,
                    "tag": 7 if (index + client) % 3 else 9,
                    "avg_kbps": 1000 + 137 * index + 1000 * client,
                    "peak_kbps": 781250 + 31 * index + 1000 * client,
                })
        self.assert_matches(apps, requests)

        display_requests = [{
            "client_id": 0, "node_id": display["bcms"][0]["node_ids"][0],
            "generation": 1, "tag": 3,
            "avg_kbps": 12345, "peak_kbps": 67890,
        }]
        self.assert_matches(display, display_requests)
        # Apps has no display request merely because SH0 is a same-name BCM.
        apps_before = oracle.recompute(apps, [])
        apps_after = oracle.recompute(apps, display_requests)
        self.assertEqual(apps_before["bcms"], apps_after["bcms"])

    def test_full_fixtures_load_through_provider_ledger(self):
        for name, expected_bcms in (
                ("yudi-waipio-apps-c-fixture.json", 18),
                ("yudi-waipio-display-c-fixture.json", 6)):
            fixture = json.loads((ROOT / "scripts/data" / name).read_text())
            lines = [json.dumps({"op": "node", **node})
                     for node in fixture["nodes"]]
            lines += [json.dumps({"op": "bcm", **bcm})
                      for bcm in fixture["bcms"]]
            lines.append(json.dumps({"op": "dump"}))
            proc = subprocess.run([str(self.binary), "provider"],
                                  input="\n".join(lines) + "\n", text=True,
                                  capture_output=True, check=False)
            self.assertEqual(proc.returncode, 0, proc.stderr)
            result = json.loads(proc.stdout)
            self.assertEqual(result["provider_nodes"], 150)
            self.assertEqual(result["provider_bcms"], expected_bcms)
            self.assertEqual(result["provider_clients"], 0)
            self.assertEqual(result["recompute_generation"], 0)
            self.assertEqual(result["synced_generation"], 0)

    def test_oracle_rejects_unknown_node_and_stale_generation(self):
        fixture = {"nodes": [{"node_id": 1, "channels": 1, "buswidth": 8,
                              "init_avg": 0, "init_peak": 0}],
                   "bcms": []}
        with self.assertRaises(ValueError):
            oracle.recompute(fixture, [{"client_id": 0, "node_id": 99,
                                        "generation": 1, "tag": 1,
                                        "avg_kbps": 1, "peak_kbps": 1}])
        with self.assertRaises(ValueError):
            oracle.recompute(fixture, [
                {"client_id": 0, "node_id": 1, "generation": 2, "tag": 1,
                 "avg_kbps": 1, "peak_kbps": 1},
                {"client_id": 0, "node_id": 1, "generation": 1, "tag": 1,
                 "avg_kbps": 1, "peak_kbps": 1},
            ])
        with self.assertRaises(ValueError):
            oracle.recompute(fixture, [
                {"client_id": 0, "node_id": 1, "generation": 0xFFFFFFFF,
                 "tag": 1, "avg_kbps": 1, "peak_kbps": 1},
                {"client_id": 0, "node_id": 1, "generation": 0,
                 "tag": 1, "avg_kbps": 1, "peak_kbps": 1},
            ])


if __name__ == "__main__":
    unittest.main()
