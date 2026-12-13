#!/usr/bin/env python3
"""Independent arithmetic oracle for yudi_voter_model differential tests.

This is test-only synthetic aggregation math. It has no device backend, does
not enumerate real XNU clients and never emits a sendable command.
"""
from __future__ import annotations

MASK = 0x3FFF
BUCKETS = 3
PERF = 1 << 3
ALWAYS = 7


def _div_min_one(num: int, base: int) -> int:
    if num and num < base:
        return 1
    return num // base


def recompute(fixture: dict, requests: list[dict], *, init: int = 0,
              synced_state: int = 0) -> dict:
    nodes = fixture["nodes"]
    by_id = {node["node_id"]: index for index, node in enumerate(nodes)}
    if len(by_id) != len(nodes):
        raise ValueError("duplicate node ID")

    # Per-client/node replacement mirrors the request lease. A later request
    # with the same generation replaces; an older generation is rejected.
    ledger: dict[tuple[int, int], dict] = {}
    client_generation: dict[int, int] = {}
    for request in requests:
        client = request["client_id"]
        node_id = request["node_id"]
        if node_id not in by_id:
            raise ValueError(f"unknown node {node_id}")
        key = (client, by_id[node_id])
        previous = ledger.get(key)
        generation = request["generation"]
        high = client_generation.get(client)
        if high is not None and (generation < high or
                                 (high == 0xFFFFFFFF and generation == 0)):
            raise ValueError("stale client generation")
        if previous is not None and generation < previous["generation"]:
            raise ValueError("stale generation")
        if (previous is not None and previous["generation"] == 0xFFFFFFFF
                and generation == 0):
            raise ValueError("generation wrap to zero is stale")
        ledger[key] = request
        client_generation[client] = generation

    sum_avg = [[0] * BUCKETS for _ in nodes]
    max_peak = [[0] * BUCKETS for _ in nodes]
    perf = [[0] * BUCKETS for _ in nodes]
    for (_, node_index), request in ledger.items():
        tag = request.get("tag", 0) or ALWAYS
        if tag & ~(ALWAYS | PERF):
            raise ValueError("invalid tag")
        for bucket in range(BUCKETS):
            if not tag & (1 << bucket):
                continue
            sum_avg[node_index][bucket] += request["avg_kbps"]
            max_peak[node_index][bucket] = max(
                max_peak[node_index][bucket], request["peak_kbps"])
            if tag & PERF and (request["avg_kbps"] or request["peak_kbps"]):
                perf[node_index][bucket] = 1

    node_output = []
    for index, node in enumerate(nodes):
        for bucket in range(BUCKETS):
            if not synced_state:
                sum_avg[index][bucket] = max(
                    sum_avg[index][bucket], node["init_avg"])
                max_peak[index][bucket] = max(
                    max_peak[index][bucket], node["init_peak"])
        node_output.append({
            "node_id": node["node_id"],
            "sum_avg": sum_avg[index],
            "max_peak": max_peak[index],
            "perf": perf[index],
        })

    node_index = {node["node_id"]: i for i, node in enumerate(nodes)}
    bcm_output = []
    for bcm in fixture["bcms"]:
        votes_x, votes_y = [], []
        for bucket in range(BUCKETS):
            agg_avg = 0
            agg_peak = 0
            perf_mode = 0
            for numeric_id in bcm["node_ids"]:
                index = node_index[numeric_id]
                node = nodes[index]
                denominator = node["channels"] * node["buswidth"]
                converted = _div_min_one(
                    sum_avg[index][bucket] * bcm["width"], denominator)
                agg_avg = max(agg_avg, converted)
                converted = _div_min_one(
                    max_peak[index][bucket] * bcm["width"], node["buswidth"])
                agg_peak = max(agg_peak, converted)
                perf_mode |= perf[index][bucket]
            scale = bcm.get("vote_scale") or 1000
            x = _div_min_one(agg_avg * scale, bcm["unit"])
            y = _div_min_one(agg_peak * scale, bcm["unit"])
            if bcm.get("enable_mask") and (x or y):
                x = 0
                y = bcm["enable_mask"]
                if perf_mode:
                    y |= bcm["perf_mode_mask"]
            votes_x.append(x)
            votes_y.append(y)

        if bcm.get("keepalive") or bcm.get("keepalive_early"):
            if init:
                votes_x = votes_y = [16000] * BUCKETS
            elif votes_x[0] == 0 and votes_y[0] == 0:
                votes_x[0] = votes_y[0] = 1
                votes_x[1] = votes_y[1] = 1
        votes_x = [min(value, MASK) for value in votes_x]
        votes_y = [min(value, MASK) for value in votes_y]
        bcm_output.append({
            "name": bcm["name"],
            "address": bcm["address"],
            "vote_x": votes_x,
            "vote_y": votes_y,
        })

    return {
        "nodes": node_output,
        "bcms": bcm_output,
        "recompute_count": 1,
        "failed_generation": 0,
    }
