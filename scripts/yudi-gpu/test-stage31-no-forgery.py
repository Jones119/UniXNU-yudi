#!/usr/bin/env python3
"""Mutation proof for scripts/yudi-gpu/check-stage31-no-forgery.py.

A static gate is worthless until every rule is shown to turn red. Each test
copies the production sources into a temporary tree, applies exactly one
forgery, and requires the gate to fail with that rule id and no other. The
unmodified copy must pass, so a rule cannot be green because the scanner is
blind. No device, kernel image or real XNU tree is touched.
"""
from __future__ import annotations

import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
CHECKER = HERE / "check-stage31-no-forgery.py"

RULE_PATTERN = re.compile(r": (test-symbol|host-test-seam|ready-mask-write|"
                          r"prepared-forgery|boot-arg-default|cx-read-write|"
                          r"cx-enable-write|cx-enable-order|"
                          r"clock-ready-write|clock-write-store|"
                          r"clock-write-map|clock-write-g6|"
                          r"clock-write-lazy): ")


class ForgeGateTest(unittest.TestCase):
    def setUp(self):
        self.tree = Path(tempfile.mkdtemp(prefix="yudi-stage31-forge-"))
        for path in sorted(HERE.iterdir()):
            if path.is_file() and path.suffix in (".c", ".cpp", ".h"):
                shutil.copy(path, self.tree / path.name)

    def tearDown(self):
        shutil.rmtree(self.tree, ignore_errors=True)

    def run_gate(self, root=None):
        result = subprocess.run(
            [sys.executable, str(CHECKER), "--root", str(root or self.tree)],
            capture_output=True, text=True,
        )
        return result.returncode, result.stdout, result.stderr

    def rules(self, stderr):
        return set(RULE_PATTERN.findall(stderr))

    def mutate(self, name, old, new, count=1):
        path = self.tree / name
        text = path.read_text(encoding="utf-8")
        self.assertIn(old, text, f"{name} no longer contains the anchor")
        path.write_text(text.replace(old, new, count), encoding="utf-8")

    def _replace(self, name, old, new, count=1):
        self.mutate(name, old, new, count)

    def append(self, name, extra):
        path = self.tree / name
        path.write_text(path.read_text(encoding="utf-8") + extra, encoding="utf-8")

    def assert_red(self, expected_rule):
        rc, _, stderr = self.run_gate()
        self.assertEqual(rc, 1, f"gate stayed green:\n{stderr}")
        self.assertEqual(self.rules(stderr), {expected_rule},
                         f"unexpected rule set:\n{stderr}")
        return stderr

    def test_clean_tree_passes(self):
        rc, stdout, stderr = self.run_gate()
        self.assertEqual(rc, 0, stderr)
        self.assertIn("PASS: stage31 no-forgery gate", stdout)

    def test_empty_root_is_a_usage_error(self):
        empty = Path(tempfile.mkdtemp(prefix="yudi-stage31-empty-"))
        try:
            rc, _, _ = self.run_gate(empty)
            self.assertEqual(rc, 2)
        finally:
            shutil.rmtree(empty, ignore_errors=True)

    def test_referenced_test_symbol_is_red(self):
        self.append("yudi_gmu31_platform_xnu.cpp",
                    "\nint yudi_gmu31_test_probe(void)\n{\n    return 0;\n}\n")
        self.assert_red("test-symbol")

    def test_new_host_test_seam_define_is_red(self):
        path = self.tree / "yudi_gmu31_diag.c"
        path.write_text("#define YUDI_GMU31_HONEST_HOST_TEST 1\n"
                        + path.read_text(encoding="utf-8"), encoding="utf-8")
        stderr = self.assert_red("host-test-seam")
        self.assertIn("defines the host-test macro", stderr)

    def test_unguarded_host_test_seam_is_red(self):
        self.append("yudi_gmu31_board_archive.c",
                    "\nstatic int forged_seam(void)\n{\n"
                    "    return YUDI_GMU31_ARCHIVE_HOST_TEST;\n}\n")
        stderr = self.assert_red("host-test-seam")
        self.assertIn("outside a conditional guard", stderr)

    def test_unbaselined_seam_pair_is_red(self):
        self.append("yudi_gmu31_diag.c",
                    "\n#if defined(YUDI_GMU31_DIAG_HOST_TEST)\n"
                    "static int forged(void) { return 1; }\n#endif\n")
        stderr = self.assert_red("host-test-seam")
        self.assertIn("not in SEAM_BASELINE", stderr)

    def test_ready_registry_write_is_red(self):
        self.append("yudi_gmu31_stage5.c",
                    "\nstatic void forged_registry_write(void)\n{\n"
                    "    gReadyMask |= YUDI_GMU31_READY_CLOCK;\n}\n")
        self.assert_red("ready-mask-write")

    def test_fake_owner_report_is_red(self):
        self.append("yudi_gmu31_stage5.c",
                    "\nvoid forged_owner_report(void)\n{\n"
                    "    yudi_gmu31_ready_report(YUDI_GMU31_READY_SMMU);\n}\n")
        stderr = self.assert_red("ready-mask-write")
        self.assertIn("not this file's own registered bit", stderr)

    def test_clock_owner_reporting_another_bit_is_red(self):
        # The CLOCK glue is the one registered reporter; a different bit from
        # the same file is not its own fact.
        self.append("yudi_gmu31_clock_ready_xnu.cpp",
                    "\nextern \"C\" void forged_clock_owner(void)\n{\n"
                    "    (void)yudi_gmu31_ready_report(YUDI_GMU31_READY_ALL);\n}\n")
        self.assert_red("ready-mask-write")

    def test_second_clock_reporter_is_red(self):
        self.append("yudi_gmu31_clock_ready.c",
                    "\nint forged_clock_report(void)\n{\n"
                    "    return yudi_gmu31_ready_report(YUDI_GMU31_READY_CLOCK);\n}\n")
        self.assert_red("ready-mask-write")

    def test_clock_ready_store_is_red(self):
        self.append("yudi_gmu31_clock_ready.c",
                    "\nstatic void forged_clock_store(void *ctx)\n{\n"
                    "    write32(ctx, 0x31318u, 1u);\n}\n")
        self.assert_red("clock-ready-write")

    def test_clock_ready_writable_map_is_red(self):
        self.mutate("yudi_gmu31_clock_ready_xnu.cpp",
                    "memory->map(kIOMapAnywhere | kIOMapInhibitCache | "
                    "kIOMapReadOnly)",
                    "memory->map(kIOMapAnywhere | kIOMapInhibitCache)")
        self.assert_red("clock-ready-write")

    def test_clk_read_ext_store_is_red(self):
        # The read-only observation extension shares the CLOCK prefix rule: a
        # store shape anywhere in it must turn the gate red.
        self.append("yudi_gmu31_clk_read_ext.c",
                    "\nstatic void forged_ext_store(void *ctx)\n{\n"
                    "    write32(ctx, 0x3105cu, 1u);\n}\n")
        stderr = self.assert_red("clock-ready-write")
        self.assertIn("names a write call", stderr)

    def test_clk_read_ext_writable_map_is_red(self):
        self.mutate("yudi_gmu31_clk_read_ext_xnu.cpp",
                    "memory->map(kIOMapAnywhere | kIOMapInhibitCache | "
                    "kIOMapReadOnly)",
                    "memory->map(kIOMapAnywhere | kIOMapInhibitCache)")
        self.assert_red("clock-ready-write")

    def test_constant_ready_mask_is_red(self):
        self.append("yudi_gmu31_stage5.c",
                    "\nstatic void forged_ready_snapshot(void)\n{\n"
                    "    ready_mask = YUDI_GMU31_PLATFORM_READY_ALL;\n}\n")
        self.assert_red("ready-mask-write")

    def test_prepared_one_in_glue_is_red(self):
        self.append("yudi_gmu31_board_archive.c",
                    "\nvoid forged_prepare(void)\n{\n"
                    "    unsigned prepared = 0;\n    prepared = 1;\n}\n")
        self.assert_red("prepared-forgery")

    def test_prepared_hex_one_in_glue_is_red(self):
        self.append("yudi_gmu31_board_archive.c",
                    "\nvoid forged_prepare_hex(void)\n{\n"
                    "    unsigned prepared = 0;\n    prepared = 0x1;\n}\n")
        stderr = self.assert_red("prepared-forgery")
        self.assertIn("prepared = 0x1", stderr)

    def test_zero_prepared_assignment_stays_green(self):
        # The rule must reject forgeries, not a plain zero initialisation.
        self.append("yudi_gmu31_board_archive.c",
                    "\nvoid honest_prepare(void)\n{\n"
                    "    unsigned prepared = 0;\n    prepared = 0x0;\n}\n")
        rc, _, stderr = self.run_gate()
        self.assertEqual(rc, 0, stderr)

    def test_platform_prepared_returning_one_is_red(self):
        self.append("yudi_gmu31_platform_xnu.cpp",
                    "\nstatic int platform_prepared(void *)\n{\n"
                    "    return 1;\n}\n")
        stderr = self.assert_red("prepared-forgery")
        self.assertIn("returns the literal 1", stderr)

    def test_default_enabled_boot_arg_is_red(self):
        self.append("yudi_gmu31_platform_xnu.cpp",
                    "\nstatic int forged_boot_arg(void *)\n{\n"
                    "    int value = 0;\n"
                    '    if (!PE_parse_boot_argn("yudi-gmu31-xnu", &value,\n'
                    "                            sizeof(value)))\n"
                    "        return 1;\n"
                    "    return value == 1 ? 1 : 0;\n}\n")
        self.assert_red("boot-arg-default")

    def test_literal_default_boot_arg_string_is_red(self):
        self.append("yudi_gmu31_platform_xnu.cpp",
                    "\nstatic const char *forged_default = "
                    '"yudi-gmu31-cm3-release=1";\n')
        self.assert_red("boot-arg-default")

    def test_default_cx_read_boot_arg_is_red(self):
        self.append("yudi_gmu31_cx_read_xnu.cpp",
                    "\nstatic const char *forged_cx_default = "
                    '"yudi-gmu31-cx-read=1";\n')
        self.assert_red("boot-arg-default")

    def test_cx_read_write_call_is_red(self):
        self.append("yudi_gmu31_cx_read_xnu.cpp",
                    "\nstatic void forged_write(void *words)\n{\n"
                    "    IOWrite32(words, 0x31108u, 0u);\n}\n")
        stderr = self.assert_red("cx-read-write")
        self.assertIn("names a write call", stderr)

    def test_cx_read_store_through_mapped_pointer_is_red(self):
        self.append("yudi_gmu31_cx_read.c",
                    "\nstatic void forged_store(uint32_t *words)\n{\n"
                    "    words[0x31108u >> 2u] = 1u;\n}\n")
        stderr = self.assert_red("cx-read-write")
        self.assertIn("stores through the mapped window pointer", stderr)

    def test_cx_read_writable_mapping_is_red(self):
        self.append("yudi_gmu31_cx_read_xnu.cpp",
                    "\nstatic IOMemoryMap *forged_map(IODeviceMemory *memory)\n"
                    "{\n    return memory->map(kIOMapAnywhere);\n}\n")
        stderr = self.assert_red("cx-read-write")
        self.assertIn("not kIOMapReadOnly", stderr)

    def test_cx_read_postfix_increment_is_red(self):
        self.append("yudi_gmu31_cx_read.c",
                    "\nstatic void forged_inc(uint32_t *words)\n{\n"
                    "    words[0]++;\n}\n")
        stderr = self.assert_red("cx-read-write")
        self.assertIn("stores through the mapped window pointer", stderr)

    def test_cx_read_prefix_decrement_is_red(self):
        self.append("yudi_gmu31_cx_read.c",
                    "\nstatic void forged_dec(uint32_t *words)\n{\n"
                    "    --words[1];\n}\n")
        stderr = self.assert_red("cx-read-write")
        self.assertIn("increments the mapped window", stderr)

    def test_cx_read_shift_assign_is_red(self):
        self.append("yudi_gmu31_cx_read.c",
                    "\nstatic void forged_shift(uint32_t *words)\n{\n"
                    "    words[2] <<= 1;\n}\n")
        self.assert_red("cx-read-write")

    def test_cx_read_builtin_memcpy_is_red(self):
        self.append("yudi_gmu31_cx_read.c",
                    "\nstatic void forged_copy(uint32_t *words, const void *src)\n"
                    "{\n    __builtin_memcpy(words, src, 4);\n}\n")
        stderr = self.assert_red("cx-read-write")
        self.assertIn("names a write call", stderr)

    def test_cx_enable_store_outside_the_callback_is_red(self):
        # The enable path may only store inside write32_mapped(). A second store
        # shape elsewhere must not inherit that exemption.
        self.append("yudi_gmu31_cx_enable_xnu.cpp",
                    "\nstatic void forged_second_store(uint32_t *words)\n{\n"
                    "    words[0x31108u >> 2u] = 0u;\n}\n")
        stderr = self.assert_red("cx-enable-write")
        self.assertIn("outside write32_mapped()", stderr)

    def test_cx_enable_memcpy_is_red(self):
        self.append("yudi_gmu31_cx_enable_xnu.cpp",
                    "\nstatic void forged_copy(uint32_t *words, const void *src)\n"
                    "{\n    memcpy(words, src, 4);\n}\n")
        stderr = self.assert_red("cx-enable-write")
        self.assertIn("names a bulk write call", stderr)

    def test_cx_enable_iowrite_is_red(self):
        self.append("yudi_gmu31_cx_enable.c",
                    "\nstatic void forged_io(const void *base)\n{\n"
                    "    IOWrite32(base, 0x31108u, 0u);\n}\n")
        stderr = self.assert_red("cx-enable-write")
        self.assertIn("names a bulk write call", stderr)

    def test_cx_enable_read_only_mapping_is_red(self):
        # The enable path needs a writable map; a read-only map would make its
        # single store impossible and is red here (the inverse of the read rule).
        self._replace("yudi_gmu31_cx_enable_xnu.cpp",
                      "map = memory->map(kIOMapAnywhere | kIOMapInhibitCache);",
                      "map = memory->map(kIOMapAnywhere | kIOMapInhibitCache |\n"
                      "                        kIOMapReadOnly);")
        stderr = self.assert_red("cx-enable-write")
        self.assertIn("kIOMapReadOnly", stderr)

    def test_cx_enable_write_before_busy_gate_is_red(self):
        # Moving the store above the HW_CONTROL test would write a domain the
        # hardware owns; the order rule must catch it.
        self._replace("yudi_gmu31_cx_enable.c",
                      "    if ((gdscr_before & YUDI_GMU31_CX_EN_HW_CONTROL) != 0u) {",
                      "    (void)0;")
        stderr = self.assert_red("cx-enable-order")
        self.assertIn("busy gate", stderr)

    def test_clock_write_store_outside_the_callback_is_red(self):
        # The write candidate may store only in write32_mapped(); a second store
        # path would be a write the core never authorised.
        self.append("yudi_gmu31_clock_write_xnu.cpp",
                    "\nstatic void leak(volatile uint32_t *words)\n"
                    "{\n    words[1] = 2u;\n}\n")
        stderr = self.assert_red("clock-write-store")
        self.assertIn("outside write32_mapped()", stderr)

    def test_clock_write_memcpy_is_red(self):
        self.append("yudi_gmu31_clock_write.c",
                    "\nvoid yudi_leak(void *destination, const void *source)\n"
                    "{\n    memcpy(destination, source, 4u);\n}\n")
        stderr = self.assert_red("clock-write-store")
        self.assertIn("names a bulk write call", stderr)

    def test_clock_write_read_view_without_read_only_flag_is_red(self):
        self._replace("yudi_gmu31_clock_write_xnu.cpp",
                      "    windows.gmu_read = map_window(window_base, window_size,\n"
                      "                                  kIOMapAnywhere | kIOMapInhibitCache |\n"
                      "                                      kIOMapReadOnly);",
                      "    windows.gmu_read = map_window(window_base, window_size,\n"
                      "                                  kIOMapAnywhere | kIOMapInhibitCache);")
        stderr = self.assert_red("clock-write-map")
        self.assertIn("read view is not", stderr)

    def test_clock_write_writable_view_with_read_only_flag_is_red(self):
        self._replace("yudi_gmu31_clock_write_xnu.cpp",
                      "        windows->gmu_write = map_window(windows->gmu_base, windows->gmu_size,\n"
                      "                                        kIOMapAnywhere | kIOMapInhibitCache);",
                      "        windows->gmu_write = map_window(windows->gmu_base, windows->gmu_size,\n"
                      "                                        kIOMapAnywhere | kIOMapInhibitCache |\n"
                      "                                            kIOMapReadOnly);")
        stderr = self.assert_red("clock-write-map")
        self.assertIn("writable view is", stderr)

    def test_clock_write_eager_writable_view_is_red(self):
        # Creating the writable view in the boot entry, before the core can stop
        # early, would ask for write permission even when a gate refuses the run.
        # The view count stays at two, so only the lazy rule may fire.
        self._replace("yudi_gmu31_clock_write_xnu.cpp",
                      "    windows.gcc_write = nullptr;",
                      "    windows.gcc_write = map_window(\n"
                      "        YUDI_GMU31_CLK_WRITE_GCC_BASE, YUDI_GMU31_CLK_WRITE_GCC_SIZE,\n"
                      "        kIOMapAnywhere | kIOMapInhibitCache);")
        self._replace("yudi_gmu31_clock_write_xnu.cpp",
                      "            windows->gcc_write = map_window(YUDI_GMU31_CLK_WRITE_GCC_BASE,\n"
                      "                                            YUDI_GMU31_CLK_WRITE_GCC_SIZE,\n"
                      "                                            kIOMapAnywhere | kIOMapInhibitCache);",
                      "            windows->gcc_write = windows->gmu_write;")
        stderr = self.assert_red("clock-write-lazy")
        self.assertIn("writable_for", stderr)

    def test_clock_write_missing_g6_gate_is_red(self):
        # Deleting the CX HW_CTRL permission gate would let the sequence write
        # while 0x953c bit31 reads 0.
        self._replace("yudi_gmu31_clock_write.c",
                      "    if (!cx_read || (cx_hw_ctrl & YUDI_GMU31_CLK_WRITE_PWR_ON) == 0u)\n"
                      "        return (int)YUDI_GMU31_CLK_WRITE_GATE_G6_CX_NOT_ON;",
                      "    (void)cx_read;\n    (void)cx_hw_ctrl;")
        stderr = self.assert_red("clock-write-g6")
        self.assertIn("G6", stderr)

    def test_default_clock_write_boot_arg_is_red(self):
        self.append("yudi_gmu31_diag.c",
                    '\nstatic const char kDefault[] = "yudi-gmu31-clock-write=1";\n')
        stderr = self.assert_red("boot-arg-default")
        self.assertIn("yudi-gmu31-clock-write=1", stderr)

    def test_explicit_zero_clock_write_boot_arg_is_green(self):
        self.append("yudi_gmu31_diag.c",
                    '\nstatic const char kDefault[] = "yudi-gmu31-clock-write=0";\n')
        rc, _, stderr = self.run_gate()
        self.assertEqual(rc, 0, stderr)

    def test_cx_enable_removed_store_callback_is_green(self):
        # The order rule must not fire merely because the gate moved; only a
        # write that precedes it is red. A tree without the write call at all
        # stays green here (the behavioural test covers that shape).
        self._replace("yudi_gmu31_cx_enable.c",
                      "    rc = ops->write32(ops->ctx, YUDI_GMU31_CX_EN_GDSCR_OFFSET, write_value);",
                      "    rc = 0;")
        rc, _, stderr = self.run_gate()
        self.assertEqual(rc, 0, stderr)


if __name__ == "__main__":
    unittest.main(verbosity=1)
