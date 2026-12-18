#!/usr/bin/env python3
"""Host tests for scripts/yudi-gpu/apply-stage40-wiring.py.

Uses synthetic bsd_init.c fixtures only: clean shape and a tree that already
contains a yudi_aks_run block. Checks apply/check/revert, byte-identical
restore, duplicate/missing/ambiguous anchors, existing markers, incomplete
blocks and that the inserted block contains only the stage40 entry (no
stage31/stage32 symbols or code). No real XNU tree or device is touched.
"""
from __future__ import annotations

import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SCRIPT = HERE / "apply-stage40-wiring.py"
PATCH = ROOT / "patches/xnu-ipados18/yudi-stage40-census-wiring.patch"


def load_module():
    spec = importlib.util.spec_from_file_location("apply_stage40_wiring", SCRIPT)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


MODULE = load_module()
BLOCK = MODULE.STAGE40_BLOCK


CLEAN_BSD_INIT = """\
/*
 * Synthetic clean bsd_init.c fixture (not real XNU source).
 */
void
bsd_init(void)
{
\tint p = 1;

\tbsd_init_kprintf("bsd_do_post - done");

\tload_init_program(p);
\tlock_trace = 1;
}
"""

AKS_BSD_INIT = """\
/*
 * Synthetic bsd_init.c fixture with a yudi_aks_run block between
 * bsd_do_post and load_init_program; no stage31/32 block is present.
 */
void
bsd_init(void)
{
\tint p = 1;

\tbsd_init_kprintf("bsd_do_post - done");

\tif (yudi_aks_run() != 0) {
\t\tprintf("yudi-aks: run failed\\n");
\t}

\tload_init_program(p);
\tlock_trace = 1;
}
"""


class WiringScriptTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="yudi-stage40-wiring-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)

    def fixture(self, name: str, text: str) -> Path:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
        return path

    def run_script(self, path: Path, *args: str) -> subprocess.CompletedProcess:
        command = [sys.executable, str(SCRIPT), "--file", str(path), *args]
        return subprocess.run(command, capture_output=True, text=True, check=False)

    def assert_apply_ok(self, result: subprocess.CompletedProcess) -> None:
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def assert_fail(self, result: subprocess.CompletedProcess) -> None:
        self.assertNotEqual(result.returncode, 0, result.stdout)

    def test_block_matches_patch_and_has_only_stage40_entry(self):
        patch_lines = PATCH.read_text(encoding="utf-8").splitlines()
        additions = [
            line[1:] for line in patch_lines
            if line.startswith("+") and not line.startswith("+++")
        ]
        expected = "\n".join(additions) + "\n"
        self.assertEqual(BLOCK, expected)
        self.assertIn('PE_parse_boot_argn("yudi-stage40-census"', BLOCK)
        self.assertIn("yudi_stage40_xnu_census", BLOCK)
        self.assertIn("__attribute__((weak_import))", BLOCK)
        self.assertIn("stage31_eligible=0", BLOCK)
        for forbidden in (
            "yudi-gmu31-xnu",
            "yudi_gmu31",
            "yudi_gmu31_xnu_stage31",
            "yudi_gmu31_xnu_stage32",
            "yudi_gmu31_board_archive",
            "CM3_SYSRESET",
            "HFI_CTRL_INIT",
        ):
            self.assertNotIn(forbidden, BLOCK)
        # The helper itself must not embed stage31/stage32 archive wiring.
        script_text = SCRIPT.read_text(encoding="utf-8")
        for forbidden in (
            "yudi-gmu31-xnu",
            "yudi_gmu31_xnu_stage31",
            "yudi_gmu31_xnu_stage32",
            "yudi_gmu31_board_archive",
        ):
            self.assertNotIn(forbidden, script_text)

    def test_check_clean_shape_does_not_write(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        result = self.run_script(path, "--check")
        self.assert_apply_ok(result)
        self.assertIn("would insert stage40 block", result.stdout)
        self.assertEqual(path.read_bytes(), original)

    def test_apply_and_revert_clean_shape_byte_identical(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        anchor = original.index(b"load_init_program(p);")
        line_start = original.rfind(b"\n", 0, anchor) + 1
        result = self.run_script(path)
        self.assert_apply_ok(result)
        applied = path.read_bytes()
        self.assertEqual(applied, original[:line_start] + BLOCK.encode("utf-8") + original[line_start:])
        self.assertEqual(applied.count(BLOCK.encode("utf-8")), 1)
        self.assertEqual(applied.count(b"load_init_program(p);"), 1)
        self.assertIn(b"yudi_stage40_xnu_census", applied)
        self.assertNotIn(b"yudi_aks_run", applied)
        for forbidden in (
            b"yudi-gmu31-xnu",
            b"yudi_gmu31",
            b"yudi_gmu31_xnu_stage31",
            b"yudi_gmu31_xnu_stage32",
        ):
            self.assertNotIn(forbidden, applied)

        check_revert = self.run_script(path, "--revert", "--check")
        self.assert_apply_ok(check_revert)
        self.assertEqual(path.read_bytes(), applied)

        revert = self.run_script(path, "--revert")
        self.assert_apply_ok(revert)
        self.assertEqual(path.read_bytes(), original)

    def test_aks_shape_check_apply_revert_byte_identical(self):
        path = self.fixture("aks/bsd_init.c", AKS_BSD_INIT)
        original = path.read_bytes()
        anchor = original.index(b"load_init_program(p);")
        line_start = original.rfind(b"\n", 0, anchor) + 1
        aks_index = original.index(b"yudi_aks_run")

        check = self.run_script(path, "--check")
        self.assert_apply_ok(check)
        self.assertEqual(path.read_bytes(), original)

        applied_result = self.run_script(path)
        self.assert_apply_ok(applied_result)
        applied = path.read_bytes()
        self.assertEqual(applied, original[:line_start] + BLOCK.encode("utf-8") + original[line_start:])
        self.assertLess(applied.index(b"yudi_aks_run"), applied.index(b"yudi_stage40_xnu_census"))
        self.assertGreater(applied.index(b"yudi_stage40_xnu_census"), aks_index)
        self.assertEqual(applied.count(b"load_init_program(p);"), 1)
        for forbidden in (
            b"yudi-gmu31-xnu",
            b"yudi_gmu31",
            b"yudi_gmu31_xnu_stage31",
            b"yudi_gmu31_xnu_stage32",
            b"CM3_SYSRESET",
            b"HFI_CTRL_INIT",
        ):
            self.assertNotIn(forbidden, applied)

        revert_check = self.run_script(path, "--revert", "--check")
        self.assert_apply_ok(revert_check)
        self.assertEqual(path.read_bytes(), applied)

        revert = self.run_script(path, "--revert")
        self.assert_apply_ok(revert)
        self.assertEqual(path.read_bytes(), original)

    def test_duplicate_apply_refused(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        self.assert_apply_ok(self.run_script(path))
        applied = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assertEqual(path.read_bytes(), applied)
        self.assertEqual(applied.count(BLOCK.encode("utf-8")), 1)

    def test_missing_anchor_fail_closed(self):
        text = CLEAN_BSD_INIT.replace("\tload_init_program(p);\n", "")
        self.assertNotIn("load_init_program(p);", text)
        path = self.fixture("missing/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assert_fail(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)

    def test_duplicate_anchor_fail_closed(self):
        text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\tload_init_program(p);\n\tload_init_program(p);\n",
        )
        path = self.fixture("duplicate/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_existing_marker_refuses_apply_and_rejects_partial_revert(self):
        marker_text = CLEAN_BSD_INIT.replace(
            "\tload_init_program(p);\n",
            "\t/* existing yudi-stage40-census marker */\n"
            "\tload_init_program(p);\n",
        )
        path = self.fixture("marker/bsd_init.c", marker_text)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path))
        self.assert_fail(self.run_script(path, "--check"))
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_incomplete_block_revert_fail_closed(self):
        path = self.fixture("incomplete/bsd_init.c", AKS_BSD_INIT)
        self.assert_apply_ok(self.run_script(path))
        corrupted = path.read_bytes().replace(b"\t\t\t}\n\t\t}\n\t}\n#endif\n", b"", 1)
        self.assertNotEqual(corrupted, path.read_bytes())
        path.write_bytes(corrupted)
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), corrupted)

    def test_revert_not_applied_fail_closed(self):
        path = self.fixture("clean/bsd_init.c", CLEAN_BSD_INIT)
        original = path.read_bytes()
        self.assert_fail(self.run_script(path, "--revert"))
        self.assert_fail(self.run_script(path, "--revert", "--check"))
        self.assertEqual(path.read_bytes(), original)

    def test_crlf_roundtrip_preserves_bytes(self):
        text = AKS_BSD_INIT.replace("\n", "\r\n")
        path = self.fixture("crlf/bsd_init.c", text)
        original = path.read_bytes()
        self.assert_apply_ok(self.run_script(path))
        applied = path.read_bytes()
        expected_block = BLOCK.replace("\n", "\r\n").encode("utf-8")
        self.assertIn(expected_block, applied)
        self.assertNotIn(b"\n", applied.replace(b"\r\n", b""))
        self.assert_apply_ok(self.run_script(path, "--revert"))
        self.assertEqual(path.read_bytes(), original)


def main() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(WiringScriptTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful():
        return 1
    print("PASS: stage40 wiring insertion script tests")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
