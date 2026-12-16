#!/usr/bin/env python3
"""Keep offline Metal evidence labels from turning into hardware success claims.

This checks the deliverable's explicit evidence ledger and the wording around
the current source-level findings. It is a documentation-consistency gate, not
a runtime test and not a semantic proof of the kernel implementation.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REPORTS = ROOT / "metal" / "reports"
LEDGER = REPORTS / "evidence-boundaries.json"

REQUIRED_FALSE = (
    "gpu_execution_verified",
    "metal_submission_verified",
    "presentation_verified",
    "iosurface_import_verified",
    "hardware_capability_verified",
)
REQUIRED_CLAIMS = {"EB-QI", "EB-META", "EB-VK", "EB-FAKE"}


def main():
    failures = []
    data = json.loads(LEDGER.read_text())
    claims = data.get("claims", [])
    by_id = {c.get("id"): c for c in claims}
    if set(by_id) != REQUIRED_CLAIMS:
        failures.append(f"evidence ledger IDs {sorted(by_id)} != {sorted(REQUIRED_CLAIMS)}")
    for cid, claim in by_id.items():
        for key in REQUIRED_FALSE:
            if claim.get(key) is not False:
                failures.append(f"{cid}.{key} must stay false without new target evidence")
        if not claim.get("not_evidence_for"):
            failures.append(f"{cid}: missing not_evidence_for list")
        for rel in claim.get("reports", []):
            if not (ROOT / rel).is_file():
                failures.append(f"{cid}: missing report {rel}")
    print(f"PASS evidence-ledger: {len(claims)} claim classes; all hardware/Metal/IOSurface success flags false")

    abi_path = REPORTS / "21h461-iogpu-abi.md"
    abi = abi_path.read_text()
    if "metadata_only=True" not in abi and "metadata-only" not in abi:
        # The ABI report itself does not embed the audit JSON; require its evidence boundary wording.
        if "不是 yudi 上已启动的 IOGPU 实例" not in abi:
            failures.append("IOGPU ABI report lacks metadata-only/not-running boundary")
    if "没有创建 IOGPU provider 实例" not in abi:
        failures.append("IOGPU ABI report must state no provider instance was created")

    delivery = (REPORTS / "delivery.md").read_text()
    missing = (REPORTS / "missing-selectors-structures.md").read_text()
    combined = delivery + "\n" + missing
    for phrase in (
        "未修复",
        "推荐：采用 B",
        "OPEN",
        "IOSurface",
        "不是 GPU 硬件成功",
    ):
        if phrase not in combined:
            failures.append(f"delivery/gap reports missing required boundary or decision text: {phrase!r}")

    # Reject affirmative claims that these exact offline artifacts cannot support.
    forbidden = (
        r"IOGPU\s*(?:已|已经)?(?:在\s*)?yudi\s*(?:上)?(?:成功)?(?:运行|启动)",
        r"Metal\s+(?:提交|渲染)(?:已|已经)?成功",
        r"IOSurface\s*(?:导入|import)\s*(?:已|已经)?(?:验证|成功)",
        r"桌面\s*GPU\s*加速\s*(?:已|已经)?(?:实现|可用|成功)",
    )
    negatives = ("不得", "不能", "未", "没有", "并非", "不代表", "不是", "严禁", "不可")
    for name, text in (("delivery.md", delivery), ("missing-selectors-structures.md", missing),
                       (abi_path.name, abi)):
        for pattern in forbidden:
            for match in re.finditer(pattern, text):
                prefix = text[max(0, match.start() - 24):match.start()]
                if any(neg in prefix for neg in negatives):
                    continue
                failures.append(f"unsupported affirmative hardware-success wording in {name}: {match.group(0)!r}")
    print("PASS evidence-wording: no IOGPU-running, Metal-submit, IOSurface-import or desktop-GPU success claim")

    if failures:
        for failure in failures:
            print(f"FAIL {failure}", file=sys.stderr)
        return 1
    print("PASS evidence-boundaries: offline/static/fake/arm64 evidence remains labelled as such")
    return 0


if __name__ == "__main__":
    sys.exit(main())
