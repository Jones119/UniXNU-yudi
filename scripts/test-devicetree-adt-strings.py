#!/usr/bin/env python3
"""Check the ADT property whitelist of a UniXNU `scripts/unixnu/devicetree.py`.

The checked file belongs to a UniXNU checkout, not to this device repository, so
a missing target reports NOT_RUN (`77`) instead of a failure. Read-only, offline;
it parses the module and never imports or runs it.
"""
from __future__ import annotations

import argparse
import ast
import sys
from pathlib import Path

REQUIRED_STRINGS = (
    'unixnu,adt-name',
    'firmware-name',
    'unixnu,clock-names',
    'unixnu,power-domain-names',
)
PHANDLE_ALIAS = 'AAPL,phandle'
PHANDLE_SPELLINGS = {'phandle', 'linux,phandle'}
NOT_RUN = 77


def module_strings(tree: ast.Module):
    """Members of the module-level `STRINGS` set literal, or None when absent."""
    for statement in tree.body:
        if not isinstance(statement, ast.Assign):
            continue
        if not any(isinstance(target, ast.Name) and target.id == 'STRINGS'
                   for target in statement.targets):
            continue
        if isinstance(statement.value, (ast.Set, ast.Tuple, ast.List)):
            return {element.value for element in statement.value.elts
                    if isinstance(element, ast.Constant) and isinstance(element.value, str)}
        return None
    return None


def phandle_alias(tree: ast.Module) -> bool:
    """Whether an AAPL,phandle alias is emitted for the FDT phandle spellings."""
    emits_alias = any(isinstance(node, ast.Constant) and node.value == PHANDLE_ALIAS
                      for node in ast.walk(tree))
    tested = set()
    for node in ast.walk(tree):
        if not isinstance(node, ast.Compare):
            continue
        for operand in (node.left, *node.comparators):
            if isinstance(operand, (ast.Tuple, ast.Set, ast.List)):
                tested |= {element.value for element in operand.elts
                           if isinstance(element, ast.Constant) and isinstance(element.value, str)}
    return emits_alias and PHANDLE_SPELLINGS <= tested


def check(path: Path) -> int:
    try:
        tree = ast.parse(path.read_text(encoding='utf-8'), filename=str(path))
    except (OSError, SyntaxError) as error:
        print(f'devicetree-adt-strings: FAIL {path}: {error}')
        return 1
    strings = module_strings(tree)
    if strings is None:
        print(f'devicetree-adt-strings: FAIL {path}: no module-level STRINGS set literal')
        return 1
    problems = [f'STRINGS missing {name}' for name in REQUIRED_STRINGS if name not in strings]
    if not phandle_alias(tree):
        problems.append('no AAPL,phandle alias for the phandle/linux,phandle branch')
    if problems:
        print(f'devicetree-adt-strings: FAIL {path}: ' + '; '.join(problems))
        return 1
    print(f'devicetree-adt-strings: PASS {path}: strings={len(strings)} '
          f'required={len(REQUIRED_STRINGS)} aapl_phandle=1')
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description='Check a UniXNU scripts/unixnu/devicetree.py ADT whitelist.')
    parser.add_argument('--devicetree', type=Path, metavar='PATH',
                        help='UniXNU scripts/unixnu/devicetree.py to check; '
                             'omit or point at a missing file for NOT_RUN (77)')
    args = parser.parse_args(argv)
    if args.devicetree is None:
        print('devicetree-adt-strings: NOT_RUN: --devicetree PATH is required '
              '(UniXNU checkout, not this repository)')
        return NOT_RUN
    if not args.devicetree.is_file():
        print(f'devicetree-adt-strings: NOT_RUN: {args.devicetree} does not exist '
              '(UniXNU checkout, not this repository)')
        return NOT_RUN
    return check(args.devicetree)


if __name__ == '__main__':
    sys.exit(main())
