#!/usr/bin/env python3
"""Tests for the review-only Waipio ICC topology extractor."""
from __future__ import annotations

import importlib.util
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/yudi_gpu_icc_topology.py"
SPEC = importlib.util.spec_from_file_location("yudi_gpu_icc_topology", SCRIPT)
assert SPEC and SPEC.loader
topo = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(topo)

MINI_IDS = r"""
#define MASTER_GFX3D 21
#define MASTER_LLCC 3
#define SLAVE_LLCC 565
#define SLAVE_EBI1 512
"""

MINI_SOURCE = r"""
static struct qcom_icc_node qnm_gpu = {
	.name = "qnm_gpu",
	.id = MASTER_GFX3D,
	.channels = 2,
	.buswidth = 32,
};
static struct qcom_icc_node qns_llcc = {
	.name = "qns_llcc",
	.id = SLAVE_LLCC,
	.channels = 4,
	.buswidth = 16,
	.num_links = 1,
	.links = { MASTER_LLCC },
};
static struct qcom_icc_node llcc_mc = {
	.name = "llcc_mc",
	.id = MASTER_LLCC,
	.channels = 4,
	.buswidth = 4,
	.num_links = 1,
	.links = { SLAVE_EBI1 },
};
static struct qcom_icc_node ebi = {
	.name = "ebi",
	.id = SLAVE_EBI1,
	.channels = 4,
	.buswidth = 4,
};
static struct qcom_icc_bcm bcm_sh0 = {
	.name = "SH0",
	.voter_idx = 0,
	.keepalive = true,
	.num_nodes = 1,
	.nodes = { &qns_llcc },
};
static struct qcom_icc_bcm bcm_mc0 = {
	.name = "MC0",
	.voter_idx = 0,
	.keepalive = true,
	.num_nodes = 1,
	.nodes = { &ebi },
};
static struct qcom_icc_bcm bcm_acv = {
	.name = "ACV",
	.voter_idx = 0,
	.enable_mask = 0x8,
	.perf_mode_mask = 0x2,
	.num_nodes = 1,
	.nodes = { &ebi },
};
static struct qcom_icc_bcm bcm_sh0_disp = {
	.name = "SH0",
	.voter_idx = 1,
	.num_nodes = 1,
	.nodes = { &qns_llcc },
};
"""


class TopologyTests(unittest.TestCase):
    def test_extracts_nodes_bcms_and_voter_identity(self):
        result = topo.extract(MINI_SOURCE, MINI_IDS)
        self.assertEqual(result["counts"], {"nodes": 4, "bcms": 4})
        self.assertEqual(result["nodes"]["qnm_gpu"]["numeric_id"], 21)
        self.assertEqual(result["nodes"]["qns_llcc"]["numeric_id"], 565)
        self.assertEqual(result["nodes"]["ebi"]["numeric_id"], 512)
        self.assertEqual(result["nodes"]["ebi"]["init_avg"], None)
        self.assertEqual(result["nodes"]["ebi"]["init_peak"], None)
        self.assertEqual(result["scope"]["init_values_proven_zero"], False)
        self.assertEqual(result["nodes"]["qns_llcc"]["links"], ["MASTER_LLCC"])
        self.assertEqual(result["nodes"]["llcc_mc"]["links"], ["SLAVE_EBI1"])
        self.assertFalse(result["scope"]["complete_routing_graph"])
        self.assertEqual(result["nodes"]["qnm_gpu"]["channels"], 2)
        self.assertEqual(result["nodes"]["qnm_gpu"]["buswidth"], 32)
        self.assertEqual(
            result["nodes"]["qns_llcc"]["bcms"],
            [{"variable": "bcm_sh0", "name": "SH0", "voter_index": 0},
             {"variable": "bcm_sh0_disp", "name": "SH0", "voter_index": 1}],
        )
        self.assertEqual(result["bcms"][0]["keepalive"], True)
        self.assertEqual(result["bcms"][0]["vote_scale"], 1000)
        self.assertEqual(result["bcms"][2]["enable_mask"], 8)
        self.assertFalse(result["scope"]["sendable_commands"])
        self.assertFalse(result["scope"]["runtime_all_client_requests"])

    def test_explicit_false_keepalive_is_false(self):
        source = MINI_SOURCE.replace("\t.keepalive = true,",
                                     "\t.keepalive = false,", 1)
        result = topo.extract(source, MINI_IDS)
        self.assertFalse(result["bcms"][0]["keepalive"])

    def test_rejects_count_and_reference_mismatch(self):
        bad_count = MINI_SOURCE.replace(".num_nodes = 1,\n\t.nodes = { &ebi },",
                                        ".num_nodes = 2,\n\t.nodes = { &ebi },", 1)
        with self.assertRaisesRegex(ValueError, "num_nodes"):
            topo.extract(bad_count, MINI_IDS)
        missing = MINI_SOURCE.replace("&qns_llcc", "&missing_node", 1)
        with self.assertRaisesRegex(ValueError, "missing nodes"):
            topo.extract(missing, MINI_IDS)

    def test_missing_or_alias_node_id_is_not_invented(self):
        with self.assertRaisesRegex(ValueError, "links.*missing_definition"):
            topo.extract(MINI_SOURCE, "#define MASTER_GFX3D 21\n")
        alias_ids = MINI_IDS + "\n#define MASTER_GFX3D MASTER_MDP\n"
        result = topo.extract(MINI_SOURCE, alias_ids, allow_unresolved_ids=True)
        self.assertIsNone(result["nodes"]["qnm_gpu"]["numeric_id"])
        self.assertEqual(result["nodes"]["qnm_gpu"]["id_status"], "unresolved_alias")

    def test_aux_is_bound_by_name_and_voter_only(self):
        result = topo.extract(MINI_SOURCE, MINI_IDS)
        resources = {
            "SH0": {"address": 0x50004, "unit": 4200000,
                    "width": 64, "vcd": 1,
                    "aux_hex": "4016400040000100"},
        }
        coverage = topo.attach_aux(result, resources)
        sh0_apps = next(b for b in result["bcms"]
                        if b["variable"] == "bcm_sh0")
        sh0_disp = next(b for b in result["bcms"]
                        if b["variable"] == "bcm_sh0_disp")
        self.assertEqual(sh0_apps["command_db"]["address"], 0x50004)
        self.assertEqual(sh0_apps["command_db"]["vcd"], 1)
        self.assertEqual(sh0_disp["command_db"]["status"],
                         "shared_name_geometry_verified_not_voter_runtime")
        self.assertEqual(sh0_disp["command_db"]["address"], 0x50004)
        self.assertEqual(coverage["apps_verified"], 1)
        self.assertEqual(coverage["apps_missing"], 2)  # MC0 and ACV absent
        self.assertEqual(coverage["display_shared_aux"], 1)

        bad = {"SH0": {"address": 0, "unit": 0, "width": 64, "vcd": 1}}
        with self.assertRaisesRegex(ValueError, "invalid aux"):
            topo.attach_aux(result, bad)

    def test_aux_coverage_is_archived_and_scope_tracks_full_coverage(self):
        result = topo.extract(MINI_SOURCE, MINI_IDS)
        resources = {
            "SH0": {"address": 0x50004, "unit": 4200000,
                    "width": 64, "vcd": 1},
            "MC0": {"address": 0x50000, "unit": 3200000,
                    "width": 16, "vcd": 0},
            "ACV": {"address": 0x50058, "unit": 1,
                    "width": 0, "vcd": 11},
        }
        coverage = topo.attach_aux(result, resources)
        self.assertEqual(result["aux_coverage"], coverage)
        self.assertIn("3/3 apps BCMs", result["scope"]["command_db_aux"])
        self.assertNotIn("missing", result["scope"]["command_db_aux"])

        archived = ROOT / "scripts/data/yudi-gpu-waipio-icc-topology.json"
        saved = json.loads(archived.read_text())
        self.assertEqual(saved["aux_coverage"]["apps_verified"], 18)
        self.assertEqual(saved["scope"]["command_db_aux"],
                         "18/18 apps BCMs have saved aux; all expected apps "
                         "BCM names are covered. Same-name display voter1 "
                         "BCMs reuse command-db geometry; this does not prove "
                         "voter1 TCS ownership, requests or completion.")
        expected_new = {
            "CO0": "20cf290040000900",
            "SN3": "5016080010000300",
            "SN4": "5016080010000300",
            "SN7": "5016080010000300",
        }
        for name, aux_hex in expected_new.items():
            bcm = next(b for b in saved["bcms"]
                       if b["name"] == name and b["voter_index"] == 0)
            self.assertEqual(bcm["command_db"]["aux_hex"], aux_hex)

    def test_real_aux_coverage_counts(self):
        source = Path("/tmp/yudi-icc-review-waipio.c")
        header = Path("/tmp/yudi-icc-review-waipio.h")
        merged = ROOT / "logs/yudi-rsc-history-route28b/aux-values-merged.json"
        if not source.exists() or not merged.exists():
            self.skipTest("pinned source or merged aux is unavailable")
        result = topo.extract(source.read_text(), header.read_text())
        resources = json.loads(merged.read_text())["resources"]
        coverage = topo.attach_aux(result, resources)
        self.assertEqual(coverage["apps_total"], 18)
        self.assertEqual(coverage["apps_verified"], 14)
        self.assertEqual(coverage["apps_missing"], 4)
        self.assertEqual(set(coverage["missing_names"]),
                         {"CO0", "SN3", "SN4", "SN7"})
        self.assertEqual(coverage["display_total"], 6)
        self.assertEqual(coverage["display_shared_aux"], 6)

    def test_c_model_fixture_is_deterministic_and_voter_scoped(self):
        result = topo.extract(MINI_SOURCE, MINI_IDS)
        resources = {
            "SH0": {"address": 0x50004, "unit": 4200000,
                    "width": 64, "vcd": 1},
            "MC0": {"address": 0x50000, "unit": 3200000,
                    "width": 16, "vcd": 0},
            "ACV": {"address": 0x50058, "unit": 1,
                    "width": 0, "vcd": 11},
        }
        topo.attach_aux(result, resources)
        fixture = topo.c_model_fixture(result, voter_index=0)
        self.assertEqual(fixture["schema"], 1)
        self.assertEqual(fixture["voter_index"], 0)
        self.assertEqual(fixture["node_count"], 4)
        self.assertEqual(fixture["bcm_count"], 3)
        self.assertEqual(fixture["floor_policy"], "explicit_zero")
        self.assertEqual(len(fixture["nodes"]), 4)
        self.assertEqual([b["name"] for b in fixture["bcms"]],
                         ["SH0", "MC0", "ACV"])
        self.assertEqual(fixture["bcms"][0]["node_ids"], [565])
        self.assertEqual(fixture["bcms"][2]["width"], 1)
        self.assertEqual(topo.c_model_fixture(result, voter_index=0), fixture)
        display = topo.c_model_fixture(result, voter_index=1)
        self.assertEqual(display["bcm_count"], 1)
        self.assertEqual(display["bcms"][0]["name"], "SH0")
        zero_id = json.loads(json.dumps(result))
        zero_id["nodes"]["qnm_gpu"]["numeric_id"] = 0
        zero_fixture = topo.c_model_fixture(zero_id, voter_index=0)
        self.assertIn(0, [n["node_id"] for n in zero_fixture["nodes"]])
        incomplete = json.loads(json.dumps(result))
        incomplete["bcms"][0].pop("command_db")
        with self.assertRaises(ValueError):
            topo.c_model_fixture(incomplete, voter_index=0)

    def test_model_import_gate_requires_aux_and_explicit_floor_policy(self):
        result = topo.extract(MINI_SOURCE, MINI_IDS)
        topo.attach_aux(result, {
            "SH0": {"address": 0x50004, "unit": 4200000,
                    "width": 64, "vcd": 1},
            "MC0": {"address": 0x50000, "unit": 3200000,
                    "width": 16, "vcd": 0},
            "ACV": {"address": 0x50058, "unit": 1,
                    "width": 0, "vcd": 11},
        })
        # Unknown floors are not silently converted to zero.
        with self.assertRaisesRegex(ValueError, "floor policy"):
            topo.model_import_plan(result)
        plan = topo.model_import_plan(result, floor_policy="explicit_zero")
        self.assertEqual(plan["voter_index"], 0)
        self.assertEqual(plan["nodes"], 4)
        self.assertEqual(plan["bcms_importable"], 3)
        self.assertEqual(plan["bcms_blocked"], 0)
        self.assertFalse(plan["all_client_requests_complete"])
        self.assertFalse(plan["recomputed_aggregate_ready"])
        self.assertEqual(plan["missing_client_requests"],
                         ["all_runtime_clients_not_enumerated"])
        self.assertEqual(plan["init_floor_provenance"],
                         "explicit_zero_assumption_not_source_fact")

    def test_import_rejects_duplicate_id_and_zero_geometry(self):
        duplicate_ids = MINI_IDS.replace("#define SLAVE_EBI1 512",
                                         "#define SLAVE_EBI1 21")
        result = topo.extract(MINI_SOURCE, duplicate_ids)
        with self.assertRaisesRegex(ValueError, "duplicate numeric node ID"):
            topo.model_import_plan(result, floor_policy="explicit_zero")

        zero_geometry = MINI_SOURCE.replace(
            '\t.channels = 4,\n\t.buswidth = 4,\n};\nstatic struct qcom_icc_bcm bcm_sh0',
            '\t.channels = 0,\n\t.buswidth = 4,\n};\nstatic struct qcom_icc_bcm bcm_sh0',
        )
        with self.assertRaisesRegex(ValueError, "unexpected geometry"):
            topo.extract(zero_geometry, MINI_IDS)

        # Non-GPU nodes are checked by the import gate rather than the
        # fixed GPU geometry assertions in extract().
        other = MINI_SOURCE.replace(
            '.name = "llcc_mc",\n\t.id = MASTER_LLCC,\n\t.channels = 4,',
            '.name = "llcc_mc",\n\t.id = MASTER_LLCC,\n\t.channels = 0,',
        )
        result = topo.extract(other, MINI_IDS)
        with self.assertRaisesRegex(ValueError, "invalid geometry"):
            topo.model_import_plan(result, floor_policy="explicit_zero")

    def test_links_and_aux_bytes_are_cross_checked(self):
        bad_links = MINI_SOURCE.replace(".links = { MASTER_LLCC }",
                                        ".links = { NOPE, NOPE }")
        with self.assertRaisesRegex(ValueError, "links"):
            topo.extract(bad_links, MINI_IDS)

        result = topo.extract(MINI_SOURCE, MINI_IDS)
        bad_aux = {"SH0": {"address": 0x50004, "unit": 4200000,
                           "width": 64, "vcd": 1, "aux_hex": "00"}}
        with self.assertRaisesRegex(ValueError, "aux_hex"):
            topo.attach_aux(result, bad_aux)

        good_aux = dict(bad_aux["SH0"],
                        aux_hex="4016400040000100")
        topo.attach_aux(result, {"SH0": good_aux})
        self.assertEqual(result["bcms"][0]["command_db"]["vcd"], 1)

    def test_real_pinned_source_and_archived_json(self):
        source = Path("/tmp/yudi-icc-review-waipio.c")
        header = Path("/tmp/yudi-icc-review-waipio.h")
        merged = ROOT / "logs/yudi-rsc-history-route28d/aux-values-stage29.json"
        archived = ROOT / "scripts/data/yudi-gpu-waipio-icc-topology.json"
        if not all(p.exists() for p in (source, header, merged)):
            archived_result = json.loads(archived.read_text())
            self.assertEqual(archived_result["counts"], {"nodes": 150, "bcms": 24})
            self.assertEqual(len({n["numeric_id"] for n in archived_result["nodes"].values()}), 150)
            self.assertEqual(archived_result["aux_coverage"]["apps_verified"], 18)
            self.assertEqual(archived_result["model_import"]["bcms_importable"], 18)
            self.assertFalse(archived_result["model_import"]["send_allowed"])
            return
        result = topo.extract(source.read_text(), header.read_text())
        topo.attach_aux(result, json.loads(merged.read_text())["resources"])
        result["model_import"] = topo.model_import_plan(
            result, floor_policy="explicit_zero"
        )
        self.assertEqual(result["counts"]["nodes"], 150)
        self.assertEqual(result["counts"]["bcms"], 24)
        self.assertEqual(result["nodes"]["qnm_gpu"]["num_links"], 2)
        self.assertIn("SLAVE_LLCC", result["nodes"]["qnm_gpu"]["links"])
        self.assertEqual(result["nodes"]["qns_llcc"]["links"], ["MASTER_LLCC"])
        self.assertEqual(result["nodes"]["llcc_mc"]["links"], ["SLAVE_EBI1"])
        self.assertEqual(result["source"]["commit"], topo.SOURCE_REVISION)
        self.assertEqual(result["source"]["sha256"],
                         "b6e4c6af78812a0999bef4f33a8a94ea29aceb46648943944b6cd21c08affa6b")
        gpu = result["nodes"]["qnm_gpu"]
        self.assertEqual(gpu["bcms"], [])
        self.assertEqual(
            [(b["name"], b["voter_index"])
             for b in result["nodes"]["qns_llcc"]["bcms"]],
            [("SH0", 0)],
        )
        self.assertEqual(
            [(b["name"], b["voter_index"])
             for b in result["nodes"]["qns_llcc_disp"]["bcms"]],
            [("SH0", 1)],
        )
        ebi = result["nodes"]["ebi"]["bcms"]
        self.assertEqual([(b["name"], b["voter_index"]) for b in ebi],
                         [("ACV", 0), ("MC0", 0)])
        if archived.exists():
            self.assertEqual(json.loads(archived.read_text()), result)
        plan = topo.model_import_plan(result, floor_policy="explicit_zero")
        self.assertEqual(plan["nodes"], 150)
        self.assertEqual(plan["bcms_total"], 18)
        self.assertEqual(plan["bcms_importable"], 18)
        self.assertEqual(plan["bcms_blocked"], 0)
        self.assertFalse(plan["recomputed_aggregate_ready"])


if __name__ == "__main__":
    unittest.main()
