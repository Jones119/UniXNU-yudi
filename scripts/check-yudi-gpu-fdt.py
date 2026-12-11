#!/usr/bin/env python3
"""Extract and validate yudi GPU hardware facts from a decoded stock FDT.

This is a read-only evidence converter, not a driver configuration generator.
Numeric cells retain their raw meaning; phandle resolution and runtime ownership
must be audited separately.  The tool refuses to bless a non-yudi chip or an
SM8550 GMU PDC window.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DTS = ROOT / 'logs/yudi-dram-20261203/runtime.dts'
EXPECTED_CHIP = 0x07030002
EXPECTED_PDC = (0x0B290000, 0x10000)


def _without_comments(text: str) -> str:
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def _node_block(text: str, header: str) -> str:
    match = re.search(r'(?m)^\s*(?:[\w.,@+/-]+:\s*)?' + re.escape(header) + r'\s*\{', text)
    if not match:
        raise ValueError(f'missing node {header}')
    opening = text.find('{', match.start())
    depth = 0
    in_string = False
    escaped = False
    for index in range(opening, len(text)):
        char = text[index]
        if in_string:
            if escaped:
                escaped = False
            elif char == '\\':
                escaped = True
            elif char == '"':
                in_string = False
            continue
        if char == '"':
            in_string = True
        elif char == '{':
            depth += 1
        elif char == '}':
            depth -= 1
            if depth == 0:
                return text[opening + 1:index]
    raise ValueError(f'unterminated node {header}')


def _statements(block: str) -> list[str]:
    """Return direct-child property statements; discard nested node bodies."""
    result = []
    start = 0
    braces = angles = 0
    in_string = False
    escaped = False
    for index, char in enumerate(block):
        if in_string:
            if escaped:
                escaped = False
            elif char == '\\':
                escaped = True
            elif char == '"':
                in_string = False
            continue
        if char == '"':
            in_string = True
        elif char == '{':
            braces += 1
        elif char == '}':
            braces -= 1
        elif braces == 0 and char == '<':
            angles += 1
        elif braces == 0 and char == '>':
            angles -= 1
        elif braces == 0 and angles == 0 and char == ';':
            result.append(block[start:index].strip())
            start = index + 1
    return result


def _property(block: str, name: str) -> str | None:
    if any(statement == name for statement in _statements(block)):
        return ''
    pattern = re.compile(r'^' + re.escape(name) + r'\s*=\s*(.*)$', re.S)
    for statement in _statements(block):
        match = pattern.match(statement)
        if match:
            return match.group(1).strip().rstrip(';').strip()
    return None


def _require_property(block: str, name: str) -> str:
    value = _property(block, name)
    if value is None:
        raise ValueError(f'missing property {name}')
    return value


def _cells(value: str) -> list[list[int]]:
    groups = re.findall(r'<([^>]*)>', value, re.S)
    if not groups:
        raise ValueError(f'no integer cells in {value!r}')
    result = []
    for group in groups:
        cells = []
        for token in group.split():
            if token.startswith('0x') or token.startswith('0X'):
                cells.append(int(token, 16))
            elif re.fullmatch(r'\d+', token):
                cells.append(int(token, 10))
            else:
                raise ValueError(f'non-numeric cell {token!r}; resolve phandles separately')
        result.append(cells)
    return result


def _one_group(block: str, name: str) -> list[int]:
    return _cells(_require_property(block, name))[0]


def _strings(block: str, name: str) -> list[str]:
    value = _require_property(block, name)
    return re.findall(r'"([^"]*)"', value)


def _named_cells(block: str, values_name: str, names_name: str,
                 widths: dict[str, int] | None = None) -> dict[str, list[int]]:
    values = _one_group(block, values_name)
    names = _strings(block, names_name)
    widths = widths or {}
    expected = sum(widths.get(name, 2) for name in names)
    if len(values) != expected:
        raise ValueError(f'{values_name}/{names_name} cell count mismatch: '
                         f'{len(values)} cells, expected {expected} for {names}')
    result = {}
    offset = 0
    for name in names:
        width = widths.get(name, 2)
        result[name] = values[offset:offset + width]
        offset += width
    return result


def _supplies(block: str, names_property: str = 'regulator-names') -> dict[str, list[int]]:
    names = _strings(block, names_property)
    return {name: _one_group(block, f'{name}-supply') for name in names}


def _windows(block: str) -> dict[str, dict[str, int]]:
    # A decoded DTS puts all <...> groups of one reg property in one statement.
    cells = _one_group(block, 'reg')
    names = _strings(block, 'reg-names')
    # Stock yudi GPU nodes use one-cell MMIO addresses and sizes.  Four cells
    # may also represent one <0 high base low base high size low size> range.
    width = 2 if len(cells) == 4 else 1
    if len(cells) % (width * 2):
        raise ValueError(f'unexpected reg cell count {len(cells)}')
    regs = [cells[index:index + width * 2] for index in range(0, len(cells), width * 2)]
    if len(regs) != len(names):
        raise ValueError(f'reg/reg-names count mismatch: {len(regs)} != {len(names)}')
    result = {}
    for name, cells in zip(names, regs):
        if len(cells) == 2:
            base, size = cells
        elif len(cells) == 4:
            base = (cells[0] << 32) | cells[1]
            size = (cells[2] << 32) | cells[3]
        else:
            raise ValueError(f'unsupported reg cell width for {name}: {cells}')
        result[name] = {'base': f'0x{base:08x}', 'size': size}
    return result


def _interrupts(block: str) -> dict[str, int]:
    cells = _one_group(block, 'interrupts')
    names = _strings(block, 'interrupt-names')
    # These stock nodes encode each GIC SPI as <0 IRQ 4>, with an optional
    # trailing phandle/flags cell in other nodes.  Accept both 3- and 4-cell
    # tuples only when the total partitions exactly into the named entries.
    width = 4 if len(cells) == len(names) * 4 else 3 if len(cells) == len(names) * 3 else 0
    if not width:
        raise ValueError(f'interrupts/interrupt-names count mismatch: {len(cells)} cells, {len(names)} names')
    return {name: cells[index + 1] for index, name in zip(range(0, len(cells), width), names)}


def audit_text(text: str) -> dict:
    text = _without_comments(text)
    gpu = _node_block(text, 'qcom,kgsl-3d0@3d00000')
    gmu = _node_block(text, 'qcom,gmu@3d69000')
    smmu = _node_block(text, 'kgsl-smmu@3da0000')
    kgsl_iommu = _node_block(text, 'qcom,kgsl-iommu@3da0000')
    zap = _node_block(text, 'gpu_microcode_region@8b91a000')

    model = _strings(gpu, 'qcom,gpu-model')
    chip_groups = _cells(_require_property(gpu, 'qcom,chipid'))
    chip_id = chip_groups[0][0]
    if model != ['Adreno730v3']:
        raise ValueError(f'unexpected GPU model: {model}')
    if chip_id != EXPECTED_CHIP:
        raise ValueError(f'chip_id mismatch: {chip_id:#010x} != {EXPECTED_CHIP:#010x}')

    gmu_windows = _windows(gmu)
    pdc = gmu_windows['gmu_pdc']
    if (int(pdc['base'], 16), pdc['size']) != EXPECTED_PDC:
        raise ValueError(f"gmu_pdc mismatch: {pdc}")

    power_parent = _node_block(gpu, 'qcom,gpu-pwrlevels')
    power_levels = []
    for match in re.finditer(r'qcom,gpu-pwrlevel@(\d+)\s*\{', power_parent):
        index = int(match.group(1))
        block = _node_block(power_parent, f'qcom,gpu-pwrlevel@{index}')
        power_levels.append({
            'index': index,
            'gpu_freq_hz': _one_group(block, 'qcom,gpu-freq')[0],
            'level': _one_group(block, 'qcom,level')[0],
            'cx_level': _one_group(block, 'qcom,cx-level')[0],
            'bus_min': _one_group(block, 'qcom,bus-min')[0],
            'bus_max': _one_group(block, 'qcom,bus-max')[0],
            'acd_level': _one_group(block, 'qcom,acd-level')[0],
        })
    power_levels.sort(key=lambda item: item['index'])

    contexts = {}
    for name in ('gfx3d_user', 'gfx3d_lpac', 'gfx3d_secure'):
        block = _node_block(kgsl_iommu, name)
        contexts[name] = _one_group(block, 'iommus')

    zap_reg = _one_group(zap, 'reg')
    if len(zap_reg) == 2:
        zap_base, zap_size = zap_reg
    else:
        zap_base, zap_size = (zap_reg[0] << 32) | zap_reg[1], (zap_reg[2] << 32) | zap_reg[3]

    cx = _node_block(text, 'qcom,gdsc@3d99108')
    gx = _node_block(text, 'qcom,gdsc@3d9905c')

    return {
        'schema': 1,
        'evidence_kind': 'stock decoded FDT; not XNU runtime verification',
        'gpu': {
            'model': model[0],
            'compatible': _strings(gpu, 'compatible'),
            'chip_id': f'0x{chip_id:08x}',
            'windows': _windows(gpu),
            'interrupts': _interrupts(gpu),
            'initial_pwrlevel': _one_group(gpu, 'qcom,initial-pwrlevel')[0],
            'ubwc_mode': _one_group(gpu, 'qcom,ubwc-mode')[0],
            'bus_table_cnoc': _one_group(gpu, 'qcom,bus-table-cnoc'),
            'bus_table_ddr': _one_group(gpu, 'qcom,bus-table-ddr'),
            'power_levels': power_levels,
            'resets': _named_cells(gpu, 'resets', 'reset-names'),
            'interconnects': _one_group(gpu, 'interconnects'),
        },
        'gmu': {
            'compatible': _strings(gmu, 'compatible'),
            'windows': gmu_windows,
            'interrupts': _interrupts(gmu),
            'iommus': _cells(_require_property(gmu, 'iommus')),
            # AOSS qmp-aop's provider has #clock-cells=<0>; all GPUCC/GCC
            # references in this node have one clock specifier cell.
            'clocks': _named_cells(gmu, 'clocks', 'clock-names', {'apb_pclk': 1}),
            'regulators': _supplies(gmu),
            'aop_mailbox': _one_group(gmu, 'mboxes'),
        },
        'smmu': {
            'compatible': _strings(smmu, 'compatible'),
            'base': f"0x{_one_group(smmu, 'reg')[0]:08x}",
            'actlr': _one_group(smmu, 'qcom,actlr'),
            'num_context_banks_override': _one_group(smmu, 'qcom,num-context-banks-override')[0],
            'num_smr_override': _one_group(smmu, 'qcom,num-smr-override')[0],
            'use_3_lvl_tables': _property(smmu, 'qcom,use-3-lvl-tables') is not None,
            'dma_coherent': _property(smmu, 'dma-coherent') is not None,
            'clocks': _named_cells(smmu, 'clocks', 'clock-names'),
            'regulators': _supplies(smmu, 'qcom,regulator-names'),
        },
        'power_domains': {
            'cx': {
                'reg': _one_group(cx, 'reg'),
                'hw_ctrl_phandle': _one_group(cx, 'hw-ctrl-addr')[0],
                'parent_phandle': _one_group(cx, 'parent-supply')[0],
                'no_status_check_on_disable':
                    _property(cx, 'qcom,no-status-check-on-disable') is not None,
            },
            'gx': {
                'reg': _one_group(gx, 'reg'),
                'domain_phandle': _one_group(gx, 'domain-addr')[0],
                'sw_reset_phandles': _one_group(gx, 'sw-reset'),
                'parent_phandle': _one_group(gx, 'parent-supply')[0],
                'reset_aon_logic': _property(gx, 'qcom,reset-aon-logic') is not None,
            },
        },
        'contexts': contexts,
        'reserved': {
            'zap': {'base': f'0x{zap_base:08x}', 'size': zap_size,
                    'no_map': _property(zap, 'no-map') is not None},
        },
        'unknowns': [
            'stream-id to context-bank/ASID assignment and stage-1 page-table ownership',
            'whether the simplified sm8475.dtsi GMU/RSCC window split is functionally equivalent to stock',
            'RPMh ARC/command-db values, interconnect paths and reset/clock ownership in XNU',
            'ZAP PAS id, SCM call convention and whether the 8 KiB reserved region is sufficient for every component',
            'cache coherency and GPU pool memory outside the XNU-managed DRAM window',
            '21H461 IOAccelerator/IOSurface/Metal ABI and display fence integration',
        ],
    }


def audit_file(path: Path) -> dict:
    report = audit_text(path.read_text(encoding='utf-8'))
    report['source'] = str(path)
    report['source_sha256'] = hashlib.sha256(path.read_bytes()).hexdigest()
    return report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('dts', nargs='?', type=Path, default=DEFAULT_DTS)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    report = audit_file(args.dts)
    rendered = json.dumps(report, indent=2) + '\n'
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(rendered, encoding='utf-8')
        print(f'PASS: yudi A730v3 FDT profile written to {args.output}')
    else:
        print(rendered, end='')
    print('No node was enabled and no hardware behavior was tested.', file=__import__('sys').stderr)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
