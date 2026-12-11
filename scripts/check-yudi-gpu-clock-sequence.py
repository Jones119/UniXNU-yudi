#!/usr/bin/env python3
"""Generate/check the offline yudi GMU clock-reset evidence matrix.

The matrix is a derived analysis artifact, not executable initialization code.
Sources are pinned to the extracted runtime FDT and yudi kernel OSS tree. No
MMIO map, kernel image, fastboot/adb command or firmware access is performed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OSS = Path('/tmp/yudi-kernel-oss')
DTS = ROOT / 'logs/yudi-dram-20261203/runtime.dts'
OUT = ROOT / 'scripts/data/yudi-gpu-clock-reset-matrix.json'


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def block(text: str, symbol: str) -> str:
    match = re.search(r'(?m)^static struct (?:clk_branch|clk_rcg2) ' +
                      re.escape(symbol) + r' = \{', text)
    if not match:
        raise ValueError(f'missing structure {symbol}')
    start = match.end() - 1
    depth = 0
    for i in range(start, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise ValueError(f'unterminated structure {symbol}')


def c_function_body(source: str, name: str) -> str:
    """Return one C function body, excluding similarly named call sites."""
    match = re.search(r'(?m)^[^\n;]*\b' + re.escape(name) +
                      r'\([^;]*?\)\s*\{', source, re.S)
    if not match:
        raise ValueError(f'{name} function missing')
    start = match.end() - 1
    depth = 0
    for pos in range(start, len(source)):
        if source[pos] == '{':
            depth += 1
        elif source[pos] == '}':
            depth -= 1
            if depth == 0:
                return source[start:pos + 1]
    raise ValueError(f'{name} function unterminated')


def integer(pattern: str, text: str, name: str) -> int:
    match = re.search(pattern, text)
    if not match:
        raise ValueError(f'{name}: missing {pattern}')
    value = match.group(1)
    return int(value, 16) if value.startswith(('0x', '0X')) else int(value)


def branch(source: str, symbol: str) -> dict:
    body = block(source, symbol)
    halt = integer(r'\.halt_reg\s*=\s*(0x[0-9a-fA-F]+)', body, symbol + '.halt_reg')
    enable = integer(r'\.enable_reg\s*=\s*(0x[0-9a-fA-F]+)', body, symbol + '.enable_reg')
    mask = integer(r'\.enable_mask\s*=\s*BIT\((\d+)\)', body, symbol + '.enable_mask')
    halt_check = re.search(r'\.halt_check\s*=\s*(BRANCH_[A-Z_]+)', body)
    if not halt_check:
        raise ValueError(f'{symbol}: missing halt_check')
    return {
        'offset': halt,
        'enable_offset': enable,
        'mask': 1 << mask,
        'halt_check': halt_check.group(1),
        'source': symbol,
    }


def rcg(source: str, symbol: str, cmd: int, cfg: int, width: int,
        requested: int | None, selected: int) -> dict:
    body = block(source, symbol)
    if f'.cmd_rcgr = 0x{cmd:x}' not in body:
        raise ValueError(f'{symbol}: cmd_rcgr differs')
    if f'.mnd_width = {width}' not in body:
        raise ValueError(f'{symbol}: mnd_width differs')
    freq_table = re.search(r'\.freq_tbl\s*=\s*(ftbl_[A-Za-z0-9_]+)', body)
    if not freq_table:
        raise ValueError(f'{symbol}: freq_tbl reference missing')
    ft = re.search(r'static const struct freq_tbl ' + freq_table.group(1) +
                   r'\[\] = \{(.*?)\};', source, re.S)
    if not ft:
        raise ValueError(f'{symbol}: cannot resolve {freq_table.group(1)}')
    rows = []
    for freq, src, pre_div, m, n in re.findall(
            r'F\((\d+),\s*(P_[A-Z0-9_]+),\s*([0-9.]+),\s*(\d+),\s*(\d+)\)', ft.group(1)):
        # F(f,s,h,m,n) stores 2*h-1 in the hardware pre_div field.
        h_twice = round(2 * float(pre_div))
        if h_twice < 1 or abs(h_twice / 2 - float(pre_div)) > 1e-9:
            raise ValueError(f'{symbol}: unsupported divider {pre_div}')
        rows.append({
            'freq_hz': int(freq), 'src': src,
            'pre_div_h': float(pre_div),
            'pre_div_raw': h_twice - 1,
            'm': int(m), 'n': int(n),
        })
    parent_map = re.search(r'parent_map\s*=\s*(gpu_cc_parent_map_\d+)', body)
    if not parent_map:
        raise ValueError(f'{symbol}: parent map missing')
    map_body = block(source, parent_map.group(1).replace('gpu_cc_', 'gpu_cc_')) \
        if False else None
    # Parent maps are arrays, not clk_rcg2 structures; resolve their entries.
    pm = re.search(r'static const struct parent_map ' + parent_map.group(1) +
                   r'\[\] = \{(.*?)\};', source, re.S)
    if not pm:
        raise ValueError(f'{symbol}: cannot resolve {parent_map.group(1)}')
    src_sel = {}
    for src, value in re.findall(r'\{\s*(P_[A-Z0-9_]+),\s*(\d+)\s*\}', pm.group(1)):
        src_sel[src] = int(value)
    for row in rows:
        row['src_sel'] = src_sel[row['src']]
        row['cfg_value'] = (row['pre_div_raw'] << 0) | (row['src_sel'] << 8) | (1 << 20)
    chosen = next(row for row in rows if row['freq_hz'] == selected)
    return {
        'cmd': cmd, 'cfg': cfg, 'mnd_width': width,
        'requested_rate_hz': requested,
        'selected_rate_hz': selected,
        'selection_policy': 'clk_rcg2_set_rate -> CEIL',
        'freq_table': rows,
        'chosen_cfg': chosen['cfg_value'],
        'update': {'bit': 0, 'polls': 500, 'delay_us': 1},
        'root_off_bit': 31,
        'note': 'CFG bit20 HW_CLK_CTRL comes from HW_CLK_CTRL_MODE; actual rate also depends on GPLL0 parent.',
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('--check', action='store_true', help='compare generated data to current file')
    parser.add_argument('--output', type=Path, default=OUT)
    args = parser.parse_args()

    gpucc_path = OSS / 'drivers/clk/qcom/gpucc-waipio.c'
    gcc_path = OSS / 'drivers/clk/qcom/gcc-waipio.c'
    gdsc_path = OSS / 'drivers/clk/qcom/gdsc-regulator.c'
    gmu_path = OSS / 'drivers/gpu/msm/adreno_gen7_gmu.c'
    iommu_path = OSS / 'drivers/gpu/msm/kgsl_iommu.c'
    rcg_path = OSS / 'drivers/clk/qcom/clk-rcg2.c'
    bulk_path = OSS / 'drivers/clk/clk-bulk.c'
    alpha_path = OSS / 'drivers/clk/qcom/clk-alpha-pll.c'
    profile_path = ROOT / 'scripts/data/yudi-gpu-hardware-profile.json'
    for path in (gpucc_path, gcc_path, gdsc_path, gmu_path, iommu_path,
                 rcg_path, bulk_path, alpha_path, DTS, profile_path):
        if not path.is_file():
            raise SystemExit(f'missing pinned input {path}')
    gpucc = gpucc_path.read_text()
    gcc = gcc_path.read_text()
    gdsc = gdsc_path.read_text()
    gmu = gmu_path.read_text()
    iommu_source = iommu_path.read_text()
    rcg_source = rcg_path.read_text()
    bulk_source = bulk_path.read_text()
    alpha_source = alpha_path.read_text()
    iommu_table = re.search(r'static const char \* const kgsl_iommu_clocks\[\] = \{(.*?)\};',
                            iommu_source, re.S)
    if not iommu_table:
        raise SystemExit('kgsl_iommu_clocks table missing')
    iommu_candidates = re.findall(r'"([^"]+)"', iommu_table.group(1))
    if len(iommu_candidates) != 10:
        raise SystemExit(f'unexpected IOMMU candidate count {len(iommu_candidates)}')
    if ('if (IS_ERR(c))\n\t\t\tcontinue;' not in iommu_source or
            'iommu->clks[iommu->num_clks++].clk = c;' not in iommu_source):
        raise SystemExit('IOMMU skip-on-error/success accounting missing')
    profile = json.loads(profile_path.read_text())
    iommu_fdt_names = list(profile['smmu']['clocks'])
    if len(iommu_fdt_names) != 6:
        raise SystemExit(f'unexpected stock IOMMU FDT clock count {len(iommu_fdt_names)}')

    # FDT clock cells were decoded by check-yudi-gpu-fdt.py; retain the raw
    # mapping here and independently assert its GMU names/cells.
    gmu_node = re.search(r'qcom,gmu@3d69000 \{(.*?)\n\t\t\};', DTS.read_text(), re.S)
    if not gmu_node:
        raise SystemExit('GMU FDT node not found')
    fdt = gmu_node.group(1)
    names = re.search(r'clock-names = "([^"]+)"(?:, "([^"]+)")*;', fdt)
    if not names or '"gmu_clk", "cxo_clk", "axi_clk", "memnoc_clk", "ahb_clk", "hub_clk", "apb_pclk"' not in fdt:
        raise SystemExit('unexpected GMU clock-names')
    cells_match = re.search(r'clocks = <([^>]+)>;', fdt)
    cells = [int(x, 16) for x in cells_match.group(1).split()]
    expected_cells = [0x28, 4, 0x28, 7, 0x24, 25, 0x24, 45, 0x28, 0, 0x28, 22, 0x8c]
    if cells != expected_cells:
        raise SystemExit(f'GMU clocks changed: {cells!r}')

    axi = branch(gcc, 'gcc_ddrss_gpu_axi_clk')
    memnoc = branch(gcc, 'gcc_gpu_memnoc_gfx_clk')
    snoc = branch(gcc, 'gcc_gpu_snoc_dvm_gfx_clk')
    cfg_ahb = branch(gcc, 'gcc_gpu_cfg_ahb_clk')
    if (axi['offset'], axi['halt_check']) != (0x81154, 'BRANCH_HALT_SKIP'):
        raise SystemExit('unexpected DDRSS GPU AXI branch')
    if (memnoc['offset'], memnoc['halt_check']) != (0x81010, 'BRANCH_HALT_VOTED'):
        raise SystemExit('unexpected MEMNOC branch')
    if (snoc['offset'], snoc['halt_check']) != (0x81018, 'BRANCH_HALT_DELAY'):
        raise SystemExit('unexpected SNOC DVM branch')

    # Validate the exact GX sequence constants against gdsc-regulator.c.
    for pattern, expected in [
        (r'#define GMEM_CLAMP_IO_MASK\s+BIT\((\d+)\)', 0),
        (r'#define GMEM_RESET_MASK\s+BIT\((\d+)\)', 4),
        (r'#define BCR_BLK_ARES_BIT\s+BIT\((\d+)\)', 0),
        (r'#define SW_COLLAPSE_MASK\s+BIT\((\d+)\)', 0),
        (r'#define PWR_ON_MASK\s+BIT\((\d+)\)', 31),
    ]:
        if integer(pattern, gdsc, 'GDSC bit') != expected:
            raise SystemExit('GDSC constant changed')
    if 'for (i = 0; i < sc->sw_reset_count; i++)' not in gdsc:
        raise SystemExit('GX sw-reset loop missing')
    gx_node_match = re.search(r'qcom,gdsc@3d9905c \{(.*?)\n\t\t\};', DTS.read_text(), re.S)
    if not gx_node_match:
        raise SystemExit('GX GDSC FDT node missing')
    gx_fdt = gx_node_match.group(1)
    gx_timeout = integer(r'qcom,gds-timeout\s*=\s*<(0x[0-9a-fA-F]+|\d+)>',
                         gx_fdt, 'GX gds-timeout')
    if gx_timeout != 500:
        raise SystemExit(f'unexpected GX timeout {gx_timeout}')
    first_boot = re.search(r'static int gen7_gmu_first_boot\(.*?\n\}', gmu, re.S)
    device_start = re.search(r'int gen7_gmu_device_start\(.*?\n\}', gmu, re.S)
    if not first_boot or 'gen7_gmu_enable_clks(adreno_dev)' not in first_boot.group(0):
        raise SystemExit('first-boot clock order differs')
    if not device_start or 'GEN7_GMU_CM3_SYSRESET, 0' not in device_start.group(0):
        raise SystemExit('CM3 reset release missing')

    enable_clks = re.search(r'int gen7_gmu_enable_clks\(.*?\n\}', gmu, re.S)
    if not enable_clks:
        raise SystemExit('gen7_gmu_enable_clks missing')
    rate_pos = enable_clks.group(0).find('kgsl_clk_set_rate(gmu->clks')
    hub_pos = enable_clks.group(0).find('kgsl_clk_set_rate(gmu->clks', rate_pos + 1)
    bulk_pos = enable_clks.group(0).find('clk_bulk_prepare_enable')
    if not (0 <= rate_pos < hub_pos < bulk_pos):
        raise SystemExit('GMU set-rate/set-rate/bulk-enable order changed')
    if 'ret != -ENODEV' not in enable_clks.group(0):
        raise SystemExit('HUB -ENODEV tolerance missing')
    for symbol in ('gpu_cc_gmu_clk_src', 'gpu_cc_hub_clk_src', 'gpu_cc_xo_clk_src'):
        body = block(gpucc, symbol)
        if '.enable_safe_config = true' not in body:
            raise SystemExit(f'{symbol} lost safe-config mode')
    if not re.search(r'static struct freq_tbl cxo_f = \{.*?\.src = 0,.*?\.pre_div = 1,',
                     rcg_source, re.S):
        raise SystemExit('standalone cxo_f src0/pre_div1 missing')
    try:
        bulk_prepare = c_function_body(bulk_source, 'clk_bulk_prepare')
        bulk_enable = c_function_body(bulk_source, 'clk_bulk_enable')
        bulk_disable = c_function_body(bulk_source, 'clk_bulk_disable')
    except ValueError as error:
        raise SystemExit(str(error))
    for name, body in (('prepare', bulk_prepare), ('enable', bulk_enable)):
        if 'for (i = 0; i < num_clks; i++)' not in body:
            raise SystemExit(f'bulk {name} forward loop missing')
    if 'clk_bulk_unprepare(i, clks)' not in bulk_prepare:
        raise SystemExit('bulk prepare failure cleanup missing')
    if 'clk_bulk_disable(i, clks)' not in bulk_enable:
        raise SystemExit('bulk enable failure cleanup missing')
    if 'while (--num_clks >= 0)' not in bulk_disable:
        raise SystemExit('bulk reverse disable loop missing')

    # GPLL0 is a fixed LUCID_EVO PLL: XNU may only vote/request, never set_rate.
    gpll0_struct = re.search(
        r'static struct clk_alpha_pll gcc_gpll0 = \{(.*?)\n\};', gcc, re.S)
    if not gpll0_struct:
        raise SystemExit('gcc_gpll0 structure missing')
    for needle in ('.offset = 0x0', '.enable_reg = 0x62018',
                   '.enable_mask = BIT(0)', 'clk_alpha_pll_fixed_lucid_evo_ops'):
        if needle not in gpll0_struct.group(1):
            raise SystemExit(f'gcc_gpll0 changed: missing {needle}')
    fixed_ops = re.search(
        r'const struct clk_ops clk_alpha_pll_fixed_lucid_evo_ops = \{(.*?)\n\};',
        alpha_source, re.S)
    if not fixed_ops:
        raise SystemExit('fixed lucid evo ops missing')
    if '.set_rate' in fixed_ops.group(1):
        raise SystemExit('gcc_gpll0 unexpectedly gained set_rate')
    for needle in ('.recalc_rate = alpha_pll_lucid_evo_recalc_rate',
                   '.enable = alpha_pll_lucid_evo_enable',
                   '.is_enabled = alpha_pll_lucid_is_enabled'):
        if needle not in fixed_ops.group(1):
            raise SystemExit(f'fixed lucid evo ops changed: missing {needle}')
    if '#define LUCID_EVO_ENABLE_VOTE_RUN\tBIT(25)' not in alpha_source:
        raise SystemExit('LUCID_EVO vote-run bit changed')
    try:
        is_enabled = c_function_body(alpha_source, 'trion_pll_is_enabled')
        recalc = c_function_body(alpha_source, 'alpha_pll_lucid_evo_recalc_rate')
        calc_rate_body = c_function_body(rcg_source, 'calc_rate')
        force_enable = c_function_body(rcg_source, 'clk_rcg2_set_force_enable')
    except ValueError as error:
        raise SystemExit(str(error))
    if '(opmode_regval & PLL_RUN) && (mode_regval & PLL_OUTCTRL)' not in is_enabled:
        raise SystemExit('trion PLL RUN/OUTCTRL check changed')
    for needle in ('LUCID_EVO_PLL_L_VAL_MASK', 'PLL_ALPHA_VAL',
                   'ALPHA_REG_16BIT_WIDTH'):
        if needle not in recalc:
            raise SystemExit(f'lucid evo recalc changed: missing {needle}')
    if 'rate *= 2;' not in calc_rate_body or 'rate /= hid_div + 1;' not in calc_rate_body:
        raise SystemExit('clk_rcg2 calc_rate divider arithmetic changed')
    if 'count = 500' not in force_enable or 'clk_rcg2_is_enabled(hw)' not in force_enable:
        raise SystemExit('clk_rcg2_set_force_enable ROOT_OFF poll changed')

    even_struct = re.search(
        r'static struct clk_alpha_pll_postdiv gcc_gpll0_out_even = \{(.*?)\n\};',
        gcc, re.S)
    if (not even_struct or '.post_div_shift = 10' not in even_struct.group(1) or
            '.width = 4' not in even_struct.group(1) or
            '.post_div_table = post_div_table_gcc_gpll0_out_even' not in even_struct.group(1)):
        raise SystemExit('gcc_gpll0_out_even post-divider changed')
    even_table = re.search(
        r'static const struct clk_div_table post_div_table_gcc_gpll0_out_even\[\] = \{(.*?)\};',
        gcc, re.S)
    if not even_table or '{ 0x1, 2 }' not in even_table.group(1):
        raise SystemExit('gcc_gpll0_out_even table changed')

    for symbol, bit in (('gcc_gpu_gpll0_clk_src', 15),
                        ('gcc_gpu_gpll0_div_clk_src', 16)):
        body = block(gcc, symbol)
        for needle in ('.enable_reg = 0x62000', f'.enable_mask = BIT({bit})',
                       '.halt_check = BRANCH_HALT_DELAY'):
            if needle not in body:
                raise SystemExit(f'{symbol} changed: missing {needle}')
    parent_map = re.search(
        r'static const struct parent_map gpu_cc_parent_map_1\[\] = \{(.*?)\};',
        gpucc, re.S)
    if (not parent_map or '{ P_GPLL0_OUT_MAIN, 5 }' not in parent_map.group(1) or
            '{ P_GPLL0_OUT_MAIN_DIV, 6 }' not in parent_map.group(1)):
        raise SystemExit('GPUCC parent map 1 GPLL0 selection changed')
    parent_data = re.search(
        r'static const struct clk_parent_data gpu_cc_parent_data_1\[\] = \{(.*?)\};',
        gpucc, re.S)
    if (not parent_data or '"gpll0_out_main"' not in parent_data.group(1) or
            '"gpll0_out_main_div"' not in parent_data.group(1)):
        raise SystemExit('GPUCC parent data 1 GPLL0 names changed')

    data = {
        'schema': 1,
        'evidence_kind': 'offline source/FDT/binary-derived analysis; no XNU backend and no hardware execution',
        'source_revision': '202c7eaa (pinned yudi-t-oss); runtime.dts extracted from stock device',
        'source_sha256': {
            str(gpucc_path.relative_to(OSS)): sha256(gpucc_path),
            str(gcc_path.relative_to(OSS)): sha256(gcc_path),
            str(gdsc_path.relative_to(OSS)): sha256(gdsc_path),
            str(gmu_path.relative_to(OSS)): sha256(gmu_path),
            str(iommu_path.relative_to(OSS)): sha256(iommu_path),
            str(rcg_path.relative_to(OSS)): sha256(rcg_path),
            str(bulk_path.relative_to(OSS)): sha256(bulk_path),
            str(alpha_path.relative_to(OSS)): sha256(alpha_path),
            str(DTS.relative_to(ROOT)): sha256(DTS),
            str(profile_path.relative_to(ROOT)): sha256(profile_path),
        },
        'gmu_bulk_clocks': {
            'gmu_clk': {'controller': 'gpucc', 'id': 4, 'rcg_offset': 0x9318,
                        'branch_offset': 0x913c},
            'cxo_clk': {'controller': 'gpucc', 'id': 7, 'rcg_offset': 0x9010,
                        'branch_offset': 0x9144},
            'axi_clk': {'controller': 'gcc', 'id': 25, 'rcg_offset': None,
                        'branch_offset': axi['offset'], 'branch': 'gcc_ddrss_gpu_axi_clk'},
            'memnoc_clk': {'controller': 'gcc', 'id': 45, 'rcg_offset': None,
                           'branch_offset': memnoc['offset'], 'branch': 'gcc_gpu_memnoc_gfx_clk'},
            'ahb_clk': {'controller': 'gpucc', 'id': 0, 'rcg_offset': None,
                        'branch_offset': 0x911c},
            'hub_clk': {'controller': 'gpucc', 'id': 22, 'rcg_offset': 0x93ec,
                        'branch_offset': 0x9148},
            'apb_pclk': {'controller': 'aoss_qmp', 'id': None, 'fdt_cell_count': 1,
                         'fdt_phandle': 0x8c, 'provider_compatible': 'qcom,waipio-aoss-qmp',
                         'enabled_when_qdss_stm_disabled': False,
                         'note': 'Linux gen7_gmu_clk_probe sets this clk pointer to NULL when CONFIG_QCOM_KGSL_QDSS_STM=n; provider/QDSS semantics need no GMU MMIO substitution.'},
        },
        'gpucc_rcg': {
            'gmu': dict(rcg(gpucc, 'gpu_cc_gmu_clk_src', 0x9318, 0x931c, 0,
                            200_000_000, 200_000_000),
                        default_first_rate_hz=200_000_000),
            'hub': rcg(gpucc, 'gpu_cc_hub_clk_src', 0x93ec, 0x93f0, 0,
                       150_000_000, 150_000_000),
            'hub_cx_div': {'offset': 0x942c, 'width': 4},
            'hub_ahb_div': {'offset': 0x9430, 'width': 4},
            'hub_cx_int_branch': 0x9148,
            'hub_aon_branch': 0x93e8,
            'gmu_defaults': {'freqs[0]': 200_000_000, 'freqs[1]': 500_000_000,
                             'source': 'gen7_gmu_clk_probe default when no valid qcom,gmu-freq-table'},
            'hub_default_source': 'gen7_init: gen7-4-0 has no gmu_hub_clk_freq, so freq ? freq : 150000000',
        },
        'gcc_branches': {
            'gcc_ddrss_gpu_axi': {k: axi[k] for k in ('offset', 'mask', 'halt_check')},
            'gcc_gpu_memnoc_gfx': {k: memnoc[k] for k in ('offset', 'mask', 'halt_check')},
            'gcc_gpu_snoc_dvm_gfx': {k: snoc[k] for k in ('offset', 'mask', 'halt_check')},
            'gcc_gpu_cfg_ahb': {'offset': cfg_ahb['offset'], 'mask': cfg_ahb['mask'],
                                'halt_check': cfg_ahb['halt_check'], 'clock_id': 42},
        },
        'iommu_clock_bulk': {
            'candidate_names_count': 10,
            'candidate_names': iommu_candidates,
            'stock_fdt_references_count': len(iommu_fdt_names),
            'stock_fdt_names': iommu_fdt_names,
            'acquisition': 'for each of 10 names, devm_clk_get; errors are skipped; num_clks counts only successfully obtained clocks',
            'runtime_enabled_count': None,
            'note': '10 is the candidate table length, 6 is what this stock IOMMU node references; neither proves the runtime number successfully acquired or enabled.',
            'cx_gdsc': 'iommu->cx_gdsc is obtained from the IOMMU node vddcx and enabled separately before the bulk clocks',
        },
        'gpll0_parent': {
            'pll_offset': 0x0, 'mode_offset': 0x0, 'l_val_offset': 0x10,
            'alpha_offset': 0x14, 'user_ctl_offset': 0x18,
            'opmode_offset': 0x4,
            'vote_offset': 0x62018,
            'postdiv_shift': 10,
            'postdiv_table': [{'raw': 1, 'div': 2}],
            'gpu_main_branch': {'offset': 0x62000, 'bit': 15},
            'gpu_div_branch': {'offset': 0x62000, 'bit': 16},
            'gpu_branch_halt_check': 'BRANCH_HALT_DELAY',
            'tcxo_hz': 19_200_000,
            'decode': 'rate=round_up_khz(19.2e6*L + (19.2e6*ALPHA>>16)); L[15:0]',
            'fixed_ops': 'clk_alpha_pll_fixed_lucid_evo_ops: prepare/enable/disable/is_enabled/recalc_rate; no set_rate',
            'xnu_may_program_pll': False,
            'enable_vote': {'reg': 0x62018, 'bit': 0,
                            'rmw': 'bits 2/3/4 are other GCC PLL votes; never write a whole value'},
            'fsm_vote_run': {'user_ctl_bit': 25,
                             'path': 'alpha_pll_lucid_evo_enable: vote bit0 then wait MODE bit31; no OUTCTRL programming'},
            'pll_enabled_check': 'trion_pll_is_enabled: OPMODE bit0 RUN && MODE bit0 OUTCTRL; in LUCID_EVO FSM vote-run mode this raw check is not the enable path: alpha_pll_lucid_evo_enable only votes and waits for MODE lock, so OPMODE=0 is compatible',
            'lock_bit': 31,
            'recalc': 'LUCID_EVO recalc always reads ALPHA as 16-bit; do not apply the generic PLL_ALPHA_EN gate',
            'branch_semantics': 'BRANCH_HALT_DELAY has no readiness bit; setting bit15/16 is only a request',
            'parent_selection': {
                'gpu_cc_parent_map_1': {
                    'main': {'src_sel': 5, 'fw_name': 'gpll0_out_main'},
                    'div': {'src_sel': 6, 'fw_name': 'gpll0_out_main_div'},
                },
            },
            'rcg_math': {
                'formula': 'rate = parent * 2 / (pre_div_raw + 1) when pre_div_raw != 0',
                'gmu': {'pre_div_raw': 2, 'divisor': 1.5, 'target_hz': 200_000_000},
                'hub': {'pre_div_raw': 3, 'divisor': 2.0, 'target_hz': 150_000_000},
            },
            'root_en_poll': {'polls': 500, 'delay_us': 1,
                             'source': 'clk_rcg2_set_force_enable polls !ROOT_OFF; yudi_gpu_rcg_force_root implements only the bit write'},
            'measured_rate_hz': None,
            'hypothetical_600m': {'l': 31, 'alpha': 0x4000, 'not_measured': True},
            'expected_600m_chain': {
                'l': 31, 'alpha': 0x4000, 'pll_hz': 600_000_000,
                'out_even_hz': 300_000_000, 'gmu_hz': 200_000_000,
                'hub_hz': 150_000_000, 'not_measured': True,
            },
            'a1_gate': [
                'require MODE bit31 locked and L!=0; in FSM mode (USER_CTL bit25) require the vote register readable and set bit0 if zero; OPMODE=0 is expected in FSM ownership and is not a blocker',
                'in direct mode (USER_CTL bit25=0) require OPMODE bit0 RUN and MODE bit0 OUTCTRL',
                'never write GPLL0 L/ALPHA/PCAL/OPMODE; only RMW vote bit0 when needed',
                'request 0x62000 bit16 only when it is 0; record that BRANCH_HALT_DELAY cannot confirm readiness',
                'decode parent and compute GMU/HUB rates from it; a non-600 MHz parent blocks A1 (parent_rate_not_nominal) pending review',
            ],
        },
        'rcg_safe_config': {
            'gmu_hub_xo_enable_safe_config': True,
            'cxo_cfg': {'src_sel': 0, 'pre_div_raw': 1,
                        'hw_clk_ctrl': 1, 'cfg_field': 0x00100001,
                        'not_cfg_field': 0x00100101},
            'gmu_cfg_field': 0x00100602,
            'hub_cfg_field': 0x00100603,
            'gmu_enable_sequence': 'set_rate(gmu200), set_rate(hub150; -ENODEV tolerated), clk_bulk_prepare_enable in FDT array order',
            'bulk_order': {'prepare_and_enable': 'forward array order; prepare failure unprepares prior prepared entries; enable failure disables prior enabled entries',
                           'wrapper_rollback': 'verify clk_bulk_prepare_enable inline wrapper in the actual headers before implementing failure cleanup',
                           'disable_and_unprepare': 'reverse array order',
                           'fdt_clock_names': ['gmu_clk', 'cxo_clk', 'axi_clk', 'memnoc_clk', 'ahb_clk', 'hub_clk', 'apb_pclk'],
                           'apb_pclk_when_qdss_stm_disabled': None},
            'unprepared_behavior': 'set_rate caches current_freq and returns without CFG/UPDATE; enable performs force ROOT_EN + configure + clear ROOT_EN',
            'disable': 'force ROOT_EN, configure cxo_f 19.2 MHz, clear ROOT_EN',
            'update': {'bit': 0, 'polls': 500, 'delay_us': 1, 'timeout': -16},
            'root_en_bit': 1,
            'hub_disable_warning': 'HUB freq table lacks CXO; use standalone cxo_f, not qcom_find_freq() lowest 150 MHz row',
            'not_a_complete_provider': True,
        },
        'gx_power_sequence': {
            'gdscr': 0x905c,
            'poll': {'offset': 0x905c, 'bit': 31, 'timeout_us': 500,
                     'post_timeout_settle_us': 500,
                     'second_poll': False,
                     'timeout_source': 'stock GX node qcom,gds-timeout=<0x1f4>; no hw_ctrl so gdsc_enable does not re-poll'},
            'sw_reset_bcrs': [
                {'offset': 0x9058, 'bit': 0},
                {'offset': 0x9358, 'bit': 0},
                {'offset': 0x958c, 'bit': 0},
            ],
            'domain': {'offset': 0x9504, 'gmem_reset_bit': 4, 'clamp_io_bit': 0},
            'reset_assert_delay_us': 1,
            'post_collapse_delay_us': 1,
            'parent': {'resource': 'mxc.lvl', 'rail': 'pm8350c_s2_gfx_voter_level',
                       'phandle': 0x35, 'upstream_resource': 'gfx.lvl',
                       'upstream_rail': 'pm8350_s5_level', 'upstream_phandle': 0x43},
            'disable_order': 'collapse SW bit0, poll PWR_ON=0 (GX has no no-status-check-on-disable), then set CLAMP_IO bit0',
            'source': 'gdsc-regulator.c gdsc_enable/gdsc_disable + stock FDT',
        },
        'first_boot_order': [
            {'order': 1, 'id': 'acd_aop', 'owner': 'AOP mailbox',
             'evidence': 'gen7_gmu_first_boot: gen7_gmu_aop_send_acd_state before CX enable'},
            {'order': 2, 'id': 'cx_regulator', 'owner': 'regulator/RPMh provider',
             'evidence': 'kgsl_pwrctrl_enable_cx_gdsc -> regulator_enable(vddcx)'},
            {'order': 3, 'id': 'gmu_set_rates', 'owner': 'Linux clock provider',
             'evidence': 'gen7_gmu_enable_clks: gmu_clk then hub_clk; CEIL selection'},
            {'order': 4, 'id': 'gmu_bulk_enable', 'owner': 'Linux clock provider',
             'evidence': 'clk_bulk_prepare_enable(all non-NULL GMU clocks), including GCC DDRSS/MEMNOC and GPUCC AHB'},
            {'order': 5, 'id': 'load_fw_and_config', 'owner': 'GMU mapping + firmware loader',
             'evidence': 'gen7_gmu_load_fw then gen7_gmu_register_config; no CPU GX BCR sequence in gen7_gmu_first_boot'},
            {'order': 6, 'id': 'cm3_sysreset', 'owner': 'GMU register after GMU mapping',
             'offset': 'GEN7_GMU_CM3_SYSRESET 0x1f800', 'release_value': 0,
             'poll': 'GEN7_GMU_CM3_FW_INIT_RESULT 0x1f81c BIT8, mask GENMASK(8,0), 100',
             'may_execute_before_gmu_mapping': False},
            {'order': 7, 'id': 'pdc_rsc_and_hfi', 'owner': 'PDC/RSCC/AOP/HFI backend',
             'evidence': 'after device start: load PDC/RSC ucode on first boot, then HFI start'},
            {'order': 8, 'id': 'iommu_start', 'owner': 'IOMMU domain + separate IOMMU clock bulk',
             'evidence': 'gen7_gpu_boot -> kgsl_mmu_start before GMU OOB/HFI GPU boot; kgsl_iommu_enable_clk separately enables CX and all successfully acquired IOMMU bulk clocks'},
            {'order': 9, 'id': 'gpu_boot', 'owner': 'GMU OOB/HFI + gen7_start + ring/IRQ backend',
             'evidence': 'not evidence of CP submission or Metal readiness'},
        ],
        'power_path_distinctions': {
            'gmu_first_boot': 'gen7_gmu_first_boot explicitly enables CX and GMU clocks; it does not call the generic KGSL GX enable path or CPU GX BCR sequence.',
            'generic_kgsl_non_gmu': 'kgsl_pwrctrl_pwrrail/clk return early when gmu_core_gpmu_isenabled; do not copy their GX-before-GPU-clock order to the GMU first-boot path.',
            'gx_gdsc_framework': 'the FDT GX regulator can perform parent mxc/gfx enable, three BCR resets, GMEM reset/clamp and GDSCR collapse when regulator_enable is called. Whether XNU uses GMU votes or CPU regulator emulation is undecided.',
            'gpu_node_parent': 'stock GPU node has no vdd-parent-supply/vdd-parent-min-corner; GX parent belongs to the GX GDSC node parent-supply=<0x35>.',
        },
        'xnu_missing_backends': [
            'RPMh ARC/regulator', 'Linux clock/RCG provider', 'ICC paths',
            'GMU/AO/RSCC mapping', 'IOMMU domains', 'AOP mailbox', 'firmware loader',
        ],
        'stock_binary_crosscheck': {
            'module': '.cache/firmware/yudi-stock/modules/gpucc-waipio.ko',
            'sha256': sha256(ROOT / '.cache/firmware/yudi-stock/modules/gpucc-waipio.ko'),
            'build_id': 'cf1800e69b0432c322132a8b52e40474f6dbb612',
            'gmu_cmd_rcgr': '0x9318', 'hub_cmd_rcgr': '0x93ec',
            'gmu_200m_row': {'src_index': 2, 'pre_div_raw': 2},
            'hub_150m_row': {'src_index': 2, 'pre_div_raw': 3},
            'parent_map_struct_size_bytes': 2,
            'gmu_parents': [[0, 0], [3, 1], [4, 3], [1, 5], [2, 6]],
            'hub_parents': [[0, 0], [4, 3], [1, 5], [2, 6]],
            'result': 'stock .ko matches source freq tables, cmd_rcgr and GPLL0_DIV src_sel=6; src_freq relocation fields are not evidence.',
        },
        'hardware_tested': False,
        'hardware_tested_meaning': 'No clock/reset/regulator write sequence in this matrix was executed. A read-only stage3b probe did run; see read_only_stage3b.',
        'read_only_stage3b': {
            'session': '55EC11C7-A0A9-4A50-BFF3-7770CB35D913',
            'vendor_boot_sha256': '0fb25743dcd14e359d4403a5e78f5db705d0928725014dbbf872330ab2b43bae',
            'boot_sha256': 'dce319bc642a8d28f0f62f5b61827b0a5938acca1d3e92e8fa2c9b7d55959b2a',
            'probe_end_rc': 0,
            'gpll0_mode': 'e0000005', 'gpll0_opmode': '00000000',
            'gpll0_l_val': '4444001f', 'gpll0_alpha': '00004000',
            'gpll0_user_ctl': '02000403', 'gpll0_vote': '00000001',
            'gpu_gpll0_branches': '00e0257f',
            'decoded_gpll0_hz': 600_000_000,
            'decoded_out_even_hz': 300_000_000,
            'gpu_gpll0_main_request': False,
            'gpu_gpll0_div_request': False,
            'gpucc_ahb_0x911c': 0,
            'gmu_rcg_cmd_cfg': [0, 0], 'hub_rcg_cmd_cfg': [0, 0],
            'xo_rcg_cmd_cfg': [0, 0],
            'gpucc_pll0_all_zero': True,
            'gpucc_pll1_l_alpha': [0, 0],
            'cape_probe_0x9534': 1,
            'device_returned_to_fastboot': True,
            'return_cause': 'not established; no panic in collected stream; do not blame or exonerate the probe without evidence',
            'b_slot_restored_to': '40d176a726a7a0a123fb7b8a6a972a2d1b175eeb3b7b29f04669a1d7d8e1222e',
        },
        'xnu_backend_integrated': False,
        'gmu_firmware_loaded': False,
        'device_operations': '2026-12-09 authorized stage3b flash/boot/recovery-log-read/B-slot restore; no set_active/A/userdata/unixnu/data-reset and no clock writes.',
        'next_experiment_boundary': [
            'A1 may only set missing requests: 0x62000 bit16 and 0x911c bit0 were zero; GPLL0 vote, GMU/CXO/HUB branches and GCC AXI/MEMNOC/SNOC request bits were already set and must not be cleared on rollback.',
            'Do not rewrite CXO RCG by default; configure GMU/HUB RCGs only after ROOT_OFF handling and pre-write sampling. Preserve all pre-existing enables.',
            'Do not write an isolated RCG/PLL/BCR or map GMU until the A1 fake-register/ownership review passes; obtain separate approval for any write/flash/boot.',
            'GX requires its parent mxc/gfx vote plus BCR/domain/clamp sequence, not just 0x905c bit0.',
        ],
    }
    text = json.dumps(data, indent=2, ensure_ascii=False) + '\n'
    if args.check:
        if not args.output.is_file() or args.output.read_text() != text:
            raise SystemExit(f'FAIL: {args.output} is stale or absent; rerun without --check')
        print(f'PASS: {args.output} matches pinned sources')
    else:
        args.output.write_text(text)
        print(f'WROTE: {args.output}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
