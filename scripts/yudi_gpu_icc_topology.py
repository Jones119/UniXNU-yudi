#!/usr/bin/env python3
"""Extract review-only Waipio node/BCM topology from pinned Linux source.

The input is the GPL-2.0 qcom waipio.c hardware description. This tool does
not copy driver code into XNU and does not emit sendable RPMh commands.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path

SOURCE_REVISION = "202c7eaa479bdee197467e5e9c044a0d07234bf6"
BCM_RE = re.compile(
    r"static struct qcom_icc_bcm\s+(?P<var>\w+)\s*=\s*\{(?P<body>.*?)\n\};",
    re.S,
)
NODE_RE = re.compile(
    r"static struct qcom_icc_node\s+(?P<var>\w+)\s*=\s*\{(?P<body>.*?)\n\};",
    re.S,
)


def body_value(body: str, key: str) -> str | None:
    match = re.search(rf"^\s*\.{re.escape(key)}\s*=\s*([^,\n]+)", body, re.M)
    return match.group(1).strip() if match else None


def int_value(body: str, key: str, default: int | None = None) -> int | None:
    value = body_value(body, key)
    if value is None:
        return default
    try:
        return int(value, 0)
    except ValueError as exc:
        raise ValueError(f"non-integer .{key}: {value}") from exc


def bool_value(body: str, key: str) -> bool:
    value = body_value(body, key)
    return value is not None and value not in {"0", "false"}


def reference_list(body: str, field: str, reference: str) -> list[str]:
    match = re.search(rf"\.{re.escape(field)}\s*=\s*\{{(?P<items>.*?)\}}", body, re.S)
    if not match:
        return []
    pattern = rf"{re.escape(reference)}(\w+)"
    return re.findall(pattern, match.group("items"))


def node_names(body: str) -> list[str]:
    return reference_list(body, "nodes", "&")


def link_names(body: str) -> list[str]:
    return reference_list(body, "links", "")


def parse_ids(header: str) -> dict[str, int | str]:
    ids: dict[str, int | str] = {}
    for match in re.finditer(
        r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+([^ \t\r\n/]+)", header, re.M
    ):
        name, value = match.groups()
        try:
            ids[name] = int(value, 0)
        except ValueError:
            ids[name] = value
    return ids


def resolve_id(symbol: str | None, ids: dict[str, int | str]) -> tuple[int | None, str]:
    if symbol is None:
        return None, "missing_symbol"
    seen: set[str] = set()
    current = symbol
    while current in ids and isinstance(ids[current], str):
        if current in seen:
            return None, "alias_cycle"
        seen.add(current)
        current = ids[current]
    value = ids.get(current)
    if isinstance(value, int):
        return value, "resolved"
    if current != symbol:
        return None, "unresolved_alias"
    return None, "missing_definition"


def extract(source: str, id_header: str = "", *,
            allow_unresolved_ids: bool = False) -> dict:
    ids = parse_ids(id_header)
    nodes: dict[str, dict] = {}
    for match in NODE_RE.finditer(source):
        body = match.group("body")
        name = body_value(body, "name")
        if not name:
            continue
        links = link_names(body)
        declared_links = int_value(body, "num_links", 0)
        if len(links) > declared_links or len(set(links)) != len(links):
            raise ValueError(
                f"{match.group('var')}: invalid links count/duplicates: "
                f"num_links={declared_links}, refs={len(links)}"
            )
        for link in links:
            link_id, link_status = resolve_id(link, ids)
            if link_id is None and not allow_unresolved_ids:
                raise ValueError(
                    f"{match.group('var')}: links {link}: {link_status}"
                )
        id_symbol = body_value(body, "id")
        numeric_id, id_status = resolve_id(id_symbol, ids)
        if numeric_id is None and not allow_unresolved_ids:
            raise ValueError(
                f"{match.group('var')}: node ID {id_symbol!r}: {id_status}"
            )
        init_avg = int_value(body, "init_avg")
        init_peak = int_value(body, "init_peak")
        nodes[match.group("var")] = {
            "name": name.strip('"'),
            "id": id_symbol,
            "numeric_id": numeric_id,
            "id_status": id_status,
            "channels": int_value(body, "channels"),
            "buswidth": int_value(body, "buswidth"),
            "init_avg": init_avg,
            "init_peak": init_peak,
            "init_floor_status": (
                "explicit_in_waipio_c" if init_avg is not None or init_peak is not None
                else "not_assigned_in_waipio_c"
            ),
            "num_links": declared_links,
            "link_initializer_count": len(links),
            "uninitialized_link_slots": declared_links - len(links),
            "links": links,
        }

    bcms = []
    for match in BCM_RE.finditer(source):
        body = match.group("body")
        name = body_value(body, "name")
        refs = node_names(body)
        declared = int_value(body, "num_nodes")
        if name is None or declared != len(refs):
            raise ValueError(
                f"{match.group('var')}: num_nodes={declared}, refs={len(refs)}"
            )
        missing = [ref for ref in refs if ref not in nodes]
        if missing:
            raise ValueError(f"{match.group('var')}: missing nodes {missing}")
        bcms.append(
            {
                "variable": match.group("var"),
                "name": name.strip('"'),
                "voter_index": int_value(body, "voter_idx", 0),
                "enable_mask": int_value(body, "enable_mask", 0),
                "perf_mode_mask": int_value(body, "perf_mode_mask", 0),
                "vote_scale": int_value(body, "vote_scale", 1000),
                "keepalive": bool_value(body, "keepalive"),
                "keepalive_early": bool_value(body, "keepalive_early"),
                "nodes": refs,
            }
        )

    node_to_bcms: dict[str, list[dict]] = {}
    for bcm in bcms:
        for ref in bcm["nodes"]:
            entry = {
                "variable": bcm["variable"],
                "name": bcm["name"],
                "voter_index": bcm["voter_index"],
            }
            node_to_bcms.setdefault(ref, []).append(entry)

    for ref, node in nodes.items():
        node["bcms"] = node_to_bcms.get(ref, [])

    for ref, geometry in {"qnm_gpu": (2, 32), "qns_llcc": (4, 16), "ebi": (4, 4)}.items():
        if ref not in nodes:
            raise ValueError(f"missing GPU path node {ref}")
        node = nodes[ref]
        if (node["channels"], node["buswidth"]) != geometry:
            raise ValueError(f"{ref}: unexpected geometry {node}")

    return {
        "source": {
            "project": "MiCode/Xiaomi_Kernel_OpenSource",
            "branch": "yudi-t-oss",
            "commit": SOURCE_REVISION,
            "path": "drivers/interconnect/qcom/waipio.c",
            "sha256": hashlib.sha256(source.encode()).hexdigest(),
            "id_header_path": "include/dt-bindings/interconnect/qcom,waipio.h",
            "license": "GPL-2.0-only; hardware facts only, no code copied to XNU",
        },
        "scope": {
            "all_named_node_bcm_and_link_fields_extracted": True,
            "complete_routing_graph": False,
            "uninitialized_link_slots_retained": True,
            "runtime_all_client_requests": False,
            "init_avg_peak_values": "only_explicit_waipio_c_assignments",
            "init_values_proven_zero": False,
            "command_db_aux": False,
            "rsc_ownership_freshness": False,
            "sendable_commands": False,
            "note": (
                "Static Linux node/BCM graph, not a proven XNU provider or "
                "the current shared voter aggregate. Zero BCM references do "
                "not mean a NoC link is absent; only that this file does not "
                "associate that node with a BCM."
            ),
        },
        "counts": {"nodes": len(nodes), "bcms": len(bcms)},
        "gpu_path": {
            "selected_aggregation_nodes": ["qnm_gpu", "qns_llcc", "llcc_mc", "ebi"],
            "note": (
                "This is a selected node/BCM association view, not a claim "
                "that qnm_gpu has only one route. qnm_gpu also links to "
                "SLAVE_GEM_NOC_CNOC; qns_llcc links to MASTER_LLCC (the "
                "llcc_mc node), and llcc_mc links to SLAVE_EBI1. qnm_gpu has no direct "
                "SH0/MC0/ACV association; SH0/MC0/ACV belong to later nodes."
            ),
        },
        "nodes": nodes,
        "bcms": bcms,
    }


def verified_aux(name: str, resource: dict) -> dict:
    address = resource.get("address")
    unit = resource.get("unit")
    width = resource.get("width")
    vcd = resource.get("vcd")
    if (not isinstance(address, int) or address <= 0 or
            not isinstance(unit, int) or unit <= 0 or
            not isinstance(width, int) or width < 0 or width > 0xffff or
            not isinstance(vcd, int) or vcd < 0 or vcd > 255):
        raise ValueError(f"invalid aux for {name}: {resource}")
    aux_hex = resource.get("aux_hex")
    if aux_hex is not None:
        try:
            raw = bytes.fromhex(aux_hex)
        except (TypeError, ValueError) as exc:
            raise ValueError(f"invalid aux_hex for {name}") from exc
        if (len(raw) != 8 or
                int.from_bytes(raw[0:4], "little") != unit or
                int.from_bytes(raw[4:6], "little") != width or
                raw[6] != vcd):
            raise ValueError(f"aux_hex disagrees with decoded fields for {name}")
    return {
        "address": address,
        "unit": unit,
        "width": width,
        "vcd": vcd,
        "aux_hex": aux_hex,
        "source": resource.get("source", "merged aux"),
    }


def attach_aux(result: dict, resources: dict[str, dict]) -> dict:
    coverage = {
        "apps_total": 0,
        "apps_verified": 0,
        "apps_missing": 0,
        "display_total": 0,
        "display_shared_aux": 0,
        "display_missing_aux": 0,
        "missing_names": [],
        "source_scope": "merged read-only command-db aux; not a current vote",
        "voter_semantics": (
            "Linux qcom_icc_bcm_init reads command-db by BCM name before "
            "selecting qp->voters[voter_idx]; voter1 reuses same-name geometry. "
            "Its TCS, requests and completion remain separate."
        ),
    }
    shared: dict[str, dict] = {}
    for bcm in result["bcms"]:
        name = bcm["name"]
        if bcm["voter_index"] == 1:
            coverage["display_total"] += 1
            if name in shared:
                bcm["command_db"] = dict(
                    shared[name],
                    status="shared_name_geometry_verified_not_voter_runtime",
                )
                coverage["display_shared_aux"] += 1
            else:
                bcm["command_db"] = {"status": "missing_shared_name_aux"}
                coverage["display_missing_aux"] += 1
            continue

        coverage["apps_total"] += 1
        resource = resources.get(name)
        if resource is None:
            bcm["command_db"] = {"status": "missing_apps_aux"}
            coverage["apps_missing"] += 1
            coverage["missing_names"].append(name)
            continue
        decoded = verified_aux(name, resource)
        bcm["command_db"] = dict(decoded, status="verified_in_saved_aux")
        shared[name] = decoded
        coverage["apps_verified"] += 1
    coverage["missing_names"] = sorted(set(coverage["missing_names"]))
    result["floor_semantics"] = {
        "source_commit": SOURCE_REVISION,
        "sources": [
            "drivers/interconnect/core.c:icc_node_add/aggregate_requests/icc_sync_state",
            "drivers/interconnect/qcom/icc-rpmh.c:qcom_icc_get_bw_stub/probe",
        ],
        "stock_qcom_get_bw": "qcom_icc_get_bw_stub sets *avg=0 and *peak=0",
        "before_sync": "aggregate_requests maxes each result with init_avg/init_peak",
        "at_sync": "icc_sync_state clears nonzero init_avg/init_peak and recomputes",
        "waipio_c_explicit_assignments": 0,
        "xnu_runtime_observed": False,
        "warning": (
            "Zero is source-proven for the stock Linux qcom get_bw stub, not "
            "an observation of the XNU port or all provider implementations."
        ),
    }
    display_note = (
        "Same-name display voter1 BCMs reuse command-db geometry; this does "
        "not prove voter1 TCS ownership, requests or completion."
    )
    if coverage["apps_missing"]:
        apps_note = (
            f"{coverage['apps_verified']}/{coverage['apps_total']} apps BCMs "
            "have saved aux; missing "
            + "/".join(coverage["missing_names"]) + ". "
        )
    else:
        apps_note = (
            f"{coverage['apps_verified']}/{coverage['apps_total']} apps BCMs "
            "have saved aux; all expected apps BCM names are covered. "
        )
    result["scope"]["command_db_aux"] = apps_note + display_note
    result["aux_coverage"] = coverage
    return coverage


def c_model_fixture(result: dict, voter_index: int = 0,
                    floor_policy: str = "explicit_zero") -> dict:
    """Emit deterministic scalar inputs for the offline C model.

    The fixture contains topology only. Requests are supplied separately by
    tests and must never be interpreted as current runtime clients or votes.
    """
    if voter_index not in (0, 1):
        raise ValueError("voter_index must be 0 (apps) or 1 (display)")
    if floor_policy != "explicit_zero":
        raise ValueError("only the labeled explicit_zero floor policy is available")
    nodes = []
    node_index = {}
    for variable, node in result["nodes"].items():
        numeric_id = node.get("numeric_id")
        if (not isinstance(numeric_id, int) or numeric_id < 0 or
                numeric_id > 0xFFFFFFFF or
                not node.get("channels") or not node.get("buswidth")):
            raise ValueError(f"invalid C model node {variable}")
        node_index[variable] = len(nodes)
        nodes.append({
            "variable": variable,
            "node_id": numeric_id,
            "channels": node["channels"],
            "buswidth": node["buswidth"],
            "init_avg": 0,
            "init_peak": 0,
            "init_floor_provenance": "explicit_zero_assumption_not_xnu_fact",
        })
    bcms = []
    for bcm in result["bcms"]:
        if bcm["voter_index"] != voter_index:
            continue
        command_db = bcm.get("command_db") or {}
        if command_db.get("status") not in (
                "verified_in_saved_aux",
                "shared_name_geometry_verified_not_voter_runtime"):
            raise ValueError(f"missing verified aux for {bcm['name']}")
        node_ids = []
        for variable in bcm["nodes"]:
            if variable not in node_index:
                raise ValueError(f"{bcm['name']}: unknown node {variable}")
            node_ids.append(result["nodes"][variable]["numeric_id"])
        if not node_ids or len(node_ids) > 55:
            raise ValueError(f"{bcm['name']}: invalid node count")
        bcms.append({
            "name": bcm["name"],
            "variable": bcm["variable"],
            "address": command_db["address"],
            "unit": command_db["unit"],
            "width": command_db["width"] or 1,
            "vcd": command_db["vcd"],
            "vote_scale": bcm.get("vote_scale") or 1000,
            "enable_mask": bcm["enable_mask"],
            "perf_mode_mask": bcm["perf_mode_mask"],
            "keepalive": int(bool(bcm["keepalive"])),
            "keepalive_early": int(bool(bcm["keepalive_early"])),
            "node_ids": node_ids,
            "aux_hex": command_db.get("aux_hex"),
        })
    return {
        "schema": 1,
        "voter_index": voter_index,
        "floor_policy": floor_policy,
        "node_count": len(nodes),
        "bcm_count": len(bcms),
        "nodes": nodes,
        "bcms": bcms,
        "source_sha256": result["source"]["sha256"],
        "topology_scope": "static selected node/BCM association; not full routing graph",
        "runtime_clients_included": False,
        "send_allowed": False,
    }


def model_import_plan(result: dict, floor_policy: str | None = None) -> dict:
    if floor_policy != "explicit_zero":
        raise ValueError("only the labeled explicit_zero floor policy is available")

    seen_ids: dict[int, str] = {}
    for name, node in result["nodes"].items():
        numeric_id = node["numeric_id"]
        if numeric_id is None:
            raise ValueError(f"unresolved node IDs block import: {name}")
        if numeric_id in seen_ids:
            raise ValueError(
                f"duplicate numeric node ID {numeric_id}: "
                f"{seen_ids[numeric_id]} and {name}"
            )
        if not node["channels"] or not node["buswidth"]:
            raise ValueError(f"invalid geometry for {name}: {node}")
        seen_ids[numeric_id] = name

    apps = [b for b in result["bcms"] if b["voter_index"] == 0]
    apps_names = [b["name"] for b in apps]
    if len(set(apps_names)) != len(apps_names):
        raise ValueError("duplicate apps BCM names block name-based aux binding")
    importable = [b for b in apps
                  if b.get("command_db", {}).get("status") ==
                  "verified_in_saved_aux"]
    blocked = [b["name"] for b in apps if b not in importable]
    unresolved_ids = [name for name, node in result["nodes"].items()
                      if node["numeric_id"] is None]
    if unresolved_ids:
        raise ValueError(f"unresolved node IDs block import: {unresolved_ids}")

    return {
        "voter_index": 0,
        "nodes": len(result["nodes"]),
        "bcms_total": len(apps),
        "bcms_importable": len(importable),
        "bcms_blocked": len(blocked),
        "blocked_names": blocked,
        "importable_variables": [b["variable"] for b in importable],
        "floor_policy": floor_policy,
        "init_floor_provenance": "explicit_zero_assumption_not_source_fact",
        "all_client_requests_complete": False,
        "missing_client_requests": ["all_runtime_clients_not_enumerated"],
        "recomputed_aggregate_ready": False,
        "send_allowed": False,
        "note": (
            "Importable means geometry plus saved aux is sufficient to construct "
            "an offline model object. It does not mean current shared votes, "
            "complete clients, ownership or a valid DDR commit."
        ),
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("--ids", type=Path, required=True,
                        help="Pinned dt-bindings/interconnect/qcom,waipio.h")
    parser.add_argument("--allow-unresolved-ids", action="store_true")
    parser.add_argument("--aux-merged", type=Path,
                        help="Existing aux-values-merged.json; never current votes")
    parser.add_argument("--floor-policy", choices=["explicit_zero"])
    parser.add_argument("--c-fixture", type=Path,
                        help="optional deterministic C model JSON for --c-voter")
    parser.add_argument("--c-voter", type=int, choices=[0, 1], default=0)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    result = extract(args.source.read_text(), args.ids.read_text(),
                     allow_unresolved_ids=args.allow_unresolved_ids)
    if args.aux_merged:
        resources = json.loads(args.aux_merged.read_text())["resources"]
        attach_aux(result, resources)
    if args.floor_policy:
        result["model_import"] = model_import_plan(result, args.floor_policy)
    if args.c_fixture:
        fixture = c_model_fixture(result, voter_index=args.c_voter,
                                  floor_policy=args.floor_policy or "explicit_zero")
        args.c_fixture.parent.mkdir(parents=True, exist_ok=True)
        args.c_fixture.write_text(json.dumps(fixture, indent=2) + "\n")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    print(f"nodes={result['counts']['nodes']} bcms={result['counts']['bcms']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
