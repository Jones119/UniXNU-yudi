#!/usr/bin/env python3
"""Verify stock firmware inventories without committing proprietary images.

The inventories record files observed in modem_a, bluetooth_a and the stock
vendor EROFS. This tool deliberately has no implicit download step and never
treats an absent proprietary blob as a hash failure in the default audit mode.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
import tomllib
from dataclasses import asdict, dataclass
from pathlib import Path, PurePosixPath

HEX = set('0123456789abcdef')


@dataclass(frozen=True)
class Record:
    group: str
    name: str
    source: str
    sha256: str
    original_path: str


@dataclass(frozen=True)
class Result:
    group: str
    name: str
    source: str
    status: str
    expected: str
    actual: str | None
    path: str | None
    detail: str


def _safe_relative(original: str, mount: str) -> str:
    root = PurePosixPath(mount)
    path = PurePosixPath(original)
    try:
        relative = path.relative_to(root)
    except ValueError as error:
        raise ValueError(f'inventory path {original!r} is outside mount {mount!r}') from error
    if not relative.parts or any(part in ('', '.', '..') for part in relative.parts):
        raise ValueError(f'unsafe inventory relative path for {original!r}')
    return relative.as_posix()


def parse_inventory(path: Path, group: str, source: str, mount: str) -> list[Record]:
    records = []
    seen = set()
    for line_number, raw in enumerate(path.read_text(encoding='utf-8').splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith('#'):
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            raise ValueError(f'{path}:{line_number}: expected SHA-256 and path')
        digest, original = parts[0].lower(), parts[1].strip()
        if len(digest) != 64 or any(c not in HEX for c in digest):
            raise ValueError(f'{path}:{line_number}: invalid SHA-256 {digest!r}')
        name = _safe_relative(original, mount)
        if name in seen:
            raise ValueError(f'{path}:{line_number}: duplicate {name}')
        seen.add(name)
        records.append(Record(group, name, source, digest, original))
    if not records:
        raise ValueError(f'{path}: no firmware records')
    return records


def load_records(config_path: Path, device: Path) -> list[Record]:
    with config_path.open('rb') as stream:
        config = tomllib.load(stream)
    groups = config.get('group')
    if not isinstance(groups, dict) or not groups:
        raise ValueError(f'{config_path}: missing [group.*] entries')
    records = []
    for group, spec in sorted(groups.items()):
        required = ('inventory', 'source', 'mount')
        missing = [key for key in required if not spec.get(key)]
        if missing:
            raise ValueError(f'{config_path}: group {group} missing {missing}')
        inventory = (device / spec['inventory']).resolve()
        if not inventory.is_file():
            raise ValueError(f'{group}: inventory not found: {inventory}')
        records.extend(parse_inventory(inventory, group, spec['source'], spec['mount']))
    return records


def _digest(path: Path) -> str:
    hasher = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            hasher.update(chunk)
    return hasher.hexdigest()


def verify_record(record: Record, roots: dict[str, Path | None]) -> Result:
    kind = record.source.split(':', 1)[0]
    aliases = {'modem_a': ('modem',), 'bluetooth_a': ('bt',), 'vendor.img': ('vendor',)}
    root = roots.get(kind)
    if root is None:
        for alias in aliases.get(kind, ()):
            if roots.get(alias) is not None:
                root = roots[alias]
                break
    if root is None:
        return Result(record.group, record.name, record.source, 'root-unavailable',
                      record.sha256, None, None, f'provide the extracted {kind} mount root')
    path = root / record.name
    if kind == 'vendor.img' and not path.is_file() and root.name != 'firmware':
        firmware_path = root / 'firmware' / record.name
        if firmware_path.is_file():
            path = firmware_path
    if not path.is_file():
        return Result(record.group, record.name, record.source, 'missing',
                      record.sha256, None, str(path), 'file is absent from the supplied root')
    actual = _digest(path)
    if actual != record.sha256:
        return Result(record.group, record.name, record.source, 'mismatch',
                      record.sha256, actual, str(path), f'expected {record.sha256}, got {actual}')
    return Result(record.group, record.name, record.source, 'ok',
                  record.sha256, actual, str(path), 'SHA-256 match')


def verify(records: list[Record], roots: dict[str, Path | None]) -> dict:
    results = [verify_record(record, roots) for record in records]
    summary = {status: 0 for status in ('ok', 'missing', 'mismatch', 'root-unavailable')}
    for result in results:
        summary[result.status] += 1
    groups = {}
    for result in results:
        group = groups.setdefault(result.group, {status: 0 for status in summary})
        group[result.status] += 1
    return {
        'schema': 1,
        'summary': summary,
        'groups': groups,
        'results': [asdict(result) for result in results],
    }


def strict_success(report: dict, selected: set[str] | None = None) -> bool:
    selected = selected or set(report['groups'])
    if not selected or any(group not in report['groups'] for group in selected):
        return False
    for group in selected:
        counts = report['groups'][group]
        if counts['ok'] == 0 or any(counts[status] for status in ('missing', 'mismatch', 'root-unavailable')):
            return False
    return True


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('-D', '--device', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--config', type=Path, default=None)
    parser.add_argument('--modem-root', type=Path, help='mounted modem_a image/ directory containing adsp*, qca6490/, ...')
    parser.add_argument('--bt-root', type=Path, help='mounted bluetooth_a image/ directory containing hpbtfw*')
    parser.add_argument('--vendor-root', type=Path, help='stock vendor mount root containing firmware/a730_*')
    parser.add_argument('--group', action='append', default=[], help='verify only this group in --strict mode')
    parser.add_argument('--strict', action='store_true',
                        help='fail unless every selected group has all files and matching hashes')
    parser.add_argument('--json', type=Path, help='write the full machine-readable report')
    args = parser.parse_args(argv)

    device = args.device.resolve()
    config = args.config or device / 'firmware-sources.toml'
    try:
        records = load_records(config, device)
        roots = {
            'modem': args.modem_root.resolve() if args.modem_root else None,
            'bt': args.bt_root.resolve() if args.bt_root else None,
            'vendor': args.vendor_root.resolve() if args.vendor_root else None,
        }
        report = verify(records, roots)
    except (OSError, ValueError, tomllib.TOMLDecodeError) as error:
        parser.exit(2, f'firmware inventory error: {error}\n')

    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print('firmware summary: ' + ', '.join(f'{key}={value}' for key, value in report['summary'].items()))
    for group, counts in report['groups'].items():
        print(f'  {group}: ' + ', '.join(f'{key}={value}' for key, value in counts.items() if value))
    bad = [result for result in report['results'] if result['status'] == 'mismatch']
    for result in bad[:20]:
        print(f"MISMATCH {result['name']}: {result['detail']}", file=sys.stderr)
    if bad:
        return 1
    selected = set(args.group) if args.group else None
    if args.strict and not strict_success(report, selected):
        print('strict firmware verification failed: selected files are absent or incomplete', file=sys.stderr)
        return 1
    if not args.strict:
        print('audit-only: missing local images are expected until extracted; use --strict after supplying roots')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
