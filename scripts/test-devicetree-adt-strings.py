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


def appends_alias(tree: ast.Module) -> bool:
    """Whether a property tuple carrying AAPL,phandle is actually appended."""
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        function = node.func
        if not (isinstance(function, ast.Attribute) and function.attr == 'append'):
            continue
        for argument in node.args:
            if isinstance(argument, (ast.Tuple, ast.List)) and any(
                    isinstance(element, ast.Constant) and element.value == PHANDLE_ALIAS
                    for element in argument.elts):
                return True
    return False


def alias_dedupe(tree: ast.Module) -> bool:
    """Whether the alias append is guarded by an `any(...)` check on the name."""
    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        if not (isinstance(node.func, ast.Name) and node.func.id == 'any'):
            continue
        for argument in node.args:
            for inner in ast.walk(argument):
                if not isinstance(inner, ast.Compare):
                    continue
                compared = any(isinstance(operator, ast.Eq) for operator in inner.ops) and any(
                    isinstance(value, ast.Constant) and value.value == PHANDLE_ALIAS
                    for value in inner.comparators)
                if compared:
                    return True
    return False


def alias_source_test(tree: ast.Module) -> bool:
    """Whether both FDT phandle spellings are tested as the alias source."""
    tested = set()
    for node in ast.walk(tree):
        if not isinstance(node, ast.Compare):
            continue
        for operand in (node.left, *node.comparators):
            if isinstance(operand, (ast.Tuple, ast.Set, ast.List)):
                tested |= {element.value for element in operand.elts
                           if isinstance(element, ast.Constant) and isinstance(element.value, str)}
    return PHANDLE_SPELLINGS <= tested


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
    if not alias_source_test(tree):
        problems.append('no phandle/linux,phandle membership test for the alias')
    if not appends_alias(tree):
        problems.append('AAPL,phandle is never appended as a property tuple')
    if not alias_dedupe(tree):
        problems.append('AAPL,phandle append has no any(...) dedupe guard')
    if problems:
        print(f'devicetree-adt-strings: FAIL {path}: ' + '; '.join(problems))
        return 1
    print(f'devicetree-adt-strings: PASS {path}: strings={len(strings)} '
          f'required={len(REQUIRED_STRINGS)} aapl_phandle=append+dedupe')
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
