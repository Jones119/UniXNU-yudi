#!/usr/bin/env python3
"""Host-side tests for the yudi QUP0 SMMU bypass planner (C179 geometry)."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

FIXTURE = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "YudiSmmuBypass.h"

#define SMMU_BYTES 0xd0000u
static uint32_t *regs;
static uint32_t rd(void *ctx, uint32_t off) { (void)ctx; return regs[off / 4]; }
static void smr(unsigned slot, uint32_t value) { regs[(0x800 + 4 * slot) / 4] = value; }
static void s2cr(unsigned slot, uint32_t value) { regs[(0xc00 + 4 * slot) / 4] = value; }
static void fixture(void) {
    regs = calloc(1, SMMU_BYTES);
    assert(regs);
    regs[0x20 / 4] = 0x4c017e71u;
    regs[0x24 / 4] = 0x6000004bu;
    regs[0x28 / 4] = 0x00005111u;
    smr(112, 0x800000e0u);
    s2cr(112, 74);
    regs[0x1000 / 4 + 74] = 0x00010000u;
    regs[0x1800 / 4 + 74] = 1u;
    regs[(128 + 74) * 0x1000 / 4] = 0;
}
static void clear(unsigned slot) { smr(slot, 0); s2cr(slot, 0); }
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    int mode = atoi(argv[1]);
    fixture();
    if (mode == 1) {
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x8c0000000ull, 8192);
        assert(!p.error); assert(p.slot == 0); assert(p.bank == 74); assert(!p.reuse);
    } else if (mode == 2) {
        smr(7, 0x800005a3u); s2cr(7, 74);
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x8c0000000ull, 8192);
        assert(!p.error); assert(p.slot == 7); assert(p.reuse);
    } else if (mode == 3) {
        smr(3, 0x800005a3u); s2cr(3, (2u << 16) | 74);
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x8c0000000ull, 8192);
        assert(p.error && strstr(p.error, "conflicting"));
    } else if (mode == 4) {
        for (unsigned i = 0; i < 112; ++i) smr(i, 0x80000000u | (0x1000u + i));
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x8c0000000ull, 8192);
        assert(p.error && strstr(p.error, "no free"));
    } else if (mode == 5) {
        regs[0x1000 / 4 + 74] = 0x00020000u;
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x8c0000000ull, 8192);
        assert(p.error && strstr(p.error, "bypass state"));
    } else if (mode == 6) {
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x1000000000ull, 8192);
        assert(p.error && strstr(p.error, "address width"));
    } else if (mode == 7) {
        clear(112);
        struct yudi_smmu_plan p = yudi_plan_qup_bypass(&(struct yudi_smmu_regs){0, rd}, 0x5a3, 0x8c0000000ull, 8192);
        assert(p.error && strstr(p.error, "UFS"));
    } else {
        return 2;
    }
    free(regs);
    puts("PASS");
    return 0;
}
"""


class SmmuPlannerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        directory = Path(cls.temp.name)
        source = directory / "test-smmu.c"
        binary = directory / "test-smmu"
        source.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([
            "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "scripts"), str(source), "-o", str(binary),
        ], check=True)
        cls.binary = binary

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_mode(self, mode):
        return subprocess.run([str(self.binary), str(mode)], capture_output=True, text=True)

    def test_c179_geometry_selects_free_slot_and_ufs_bank(self):
        result = self.run_mode(1)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_existing_exact_qup_route_can_be_reused(self):
        result = self.run_mode(2)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_faulting_or_masked_overlap_is_rejected(self):
        result = self.run_mode(3)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_no_free_slot_is_rejected(self):
        result = self.run_mode(4)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_non_bypass_ufs_bank_is_rejected(self):
        result = self.run_mode(5)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_dma_above_36_bits_is_rejected(self):
        result = self.run_mode(6)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_missing_ufs_route_is_rejected(self):
        result = self.run_mode(7)
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
