#!/usr/bin/env python3
"""Fail early when a reproducible yudi build lacks a required local input.

This checks inputs, not hardware. It never downloads a proprietary image and
never writes to a device. The boot DTB is the ~470 KiB stock base tree under
uefi-yudi/Resources/DTBs; the ~2.8 KiB payload hardware.dtb is a different ADT
artifact and must not be passed to `unixnu bootimg --dtb`.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import sys
import tomllib
from pathlib import Path

ARGS_LIMIT = 1000
MIN_BOOT_DTB = 64 * 1024
MAX_BOOT_DTB = 2 * 1024 * 1024
BOOT_DTB_SHA256 = 'ce90f88b645ffdcc844ede7b0c57162c082079c4ee162f6b6e262389066b2d31'


def kernel_args_bytes(args: list[str]) -> int:
    return len(' '.join(args).encode('utf-8'))


def check_hash(path: Path, expected: str | None, label: str) -> list[str]:
    if expected is None:
        return []
    if not path.is_file():
        return [f'{label}: missing {path}']
    digest = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b''):
            digest.update(chunk)
    if digest.hexdigest().lower() != expected.lower():
        return [f'{label}: SHA-256 mismatch for {path}: expected {expected}, got {digest.hexdigest()}']
    return []


def dtb_is_boot_base(size: int) -> bool:
    return MIN_BOOT_DTB <= size <= MAX_BOOT_DTB


def check_firmware(uefi: Path | None, board: dict) -> list[str]:
    problems = []
    if uefi is None:
        return ['UEFI checkout not supplied (--uefi or UNIXNU_UEFI)']
    dsc = board.get('firmware', {}).get('dsc')
    if not dsc:
        problems.append('board.toml: firmware.dsc is not set')
    elif not (uefi / dsc).is_file():
        problems.append(f'firmware.dsc: missing {uefi / dsc}')
    for command in ('python3', 'make'):
        if shutil.which(command) is None:
            problems.append(f'required tool not found in PATH: {command}')
    return problems


def check_inputs(device: Path, board: dict, uefi: Path | None, out: Path | None,
                 require_seed: bool = True, dtb: Path | None = None,
                 require_kernel: bool = False) -> list[str]:
    problems = []
    firmware = device / '.cache/firmware/yudi-stock/images'
    expected = {
        'vendor_boot.img': 'fce671b5d5be78f4fb9b5e40cfddfe9ee0ff8b0e9b22954c08b4899e81a459b3',
        'boot.img': '231ed7e55cf213aa89b2252a07ef264ad1d7d701b06b281f3623526003a0bb21',

        'uefi.elf': 'a71da63928698ca107e11222fbbe15315346825b1b6f4ee7dfd0035dc2ad658a',
        'uefiplat.cfg': '5116faca4329b3b9677b22051f2edb079083a6b4180a3688cecbf1af89c323bf',
    }
    for name, digest in expected.items():
        path = firmware / name
        if not path.is_file():
            problems.append(f'required stock input missing: {path}')
        else:
            problems.extend(check_hash(path, digest, name))

    seed = device / '.cache/seed/owner-data-100g.dbr'
    if require_seed and not seed.is_file():
        problems.append(f'Data seed missing: {seed} (use --skip-seed only for kernel-only checks)')

    if uefi is not None:
        dtb = dtb or uefi / 'Resources/DTBs/yudi.dtb'
    if dtb is None:
        problems.append('boot DTB not supplied (--dtb, --uefi or UNIXNU_UEFI)')
    elif not dtb.is_file():
        problems.append(f'stock boot DTB missing: {dtb}')
    else:
        problems.extend(check_hash(dtb, BOOT_DTB_SHA256, 'stock boot DTB'))
        if not dtb_is_boot_base(dtb.stat().st_size):
            problems.append(
                f'boot DTB {dtb} has unexpected size {dtb.stat().st_size}; '
                'pass the stock base DTB (normally ~470 KiB), not payload build/yudi/hardware.dtb')

    unixnu = board.get('package', {}).get('unixnu')
    if unixnu:
        root = (device / unixnu).resolve()
        trust = root / 'build/original-static-system-trust/original-static-system.bundle'
        if not trust.is_file():
            problems.append(f'original static trust bundle missing: {trust}')
    else:
        problems.append('board.toml: package.unixnu is not set')

    args = board.get('payload', {}).get('kernel_args', [])
    size = kernel_args_bytes(args)
    if size >= ARGS_LIMIT:
        problems.append(f'kernel args are {size} B, limit is {ARGS_LIMIT} B; remove/move diagnostics')

    if require_kernel and out is not None:
        kernel = out / 'yudi/ipados-17.7.11-21H461/yudi/kernel/kernel.macho'
        # A clean first build may legitimately have no kernel yet. When one is
        # present, reject an empty/truncated artifact before packaging it.
        if kernel.exists() and (not kernel.is_file() or kernel.stat().st_size == 0):
            problems.append(f'kernel artifact is empty or not a regular file: {kernel}')
    return problems


def stage_boot_dtb(device: Path, uefi: Path, tree: Path) -> list[str]:
    source = uefi / 'Resources/DTBs/yudi.dtb'
    problems = check_hash(source, BOOT_DTB_SHA256, 'stock boot DTB')
    if source.is_file() and not dtb_is_boot_base(source.stat().st_size):
        problems.append(f'boot DTB has unexpected size: {source}')
    if problems:
        return problems
    destination = tree / 'build/yudi/yudi.dtb'
    if destination.is_symlink():
        problems.append(f'refusing to stage through a symlink: {destination}')
        return problems
    if destination.exists():
        if destination.is_file() and hashlib.sha256(destination.read_bytes()).hexdigest() == BOOT_DTB_SHA256:
            print(f'boot DTB already staged: {destination}')
            return []
        problems.append(f'refusing to overwrite unexpected existing DTB: {destination}')
        return problems
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(source.read_bytes())
    if hashlib.sha256(destination.read_bytes()).hexdigest() != BOOT_DTB_SHA256:
        problems.append(f'staged DTB hash verification failed: {destination}')
        return problems
    print(f'staged stock boot DTB: {destination}')
    return []


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('-D', '--device', type=Path,
                        default=Path(os.environ.get('UNIXNU_DEVICE', Path(__file__).resolve().parents[1])))
    parser.add_argument('--uefi', type=Path, default=Path(os.environ['UNIXNU_UEFI']) if os.environ.get('UNIXNU_UEFI') else None)
    parser.add_argument('--out', type=Path, default=Path(os.environ.get('UNIXNU_OUT', '/home/gaojie/work/out')))
    parser.add_argument('--dtb', type=Path)
    parser.add_argument('--firmware-only', action='store_true')
    parser.add_argument('--stage-dtb', action='store_true',
                        help='copy the hash-pinned stock base DTB into UNIXNU_DEVICE build tree')
    parser.add_argument('--skip-seed', action='store_true')
    parser.add_argument('--require-kernel', action='store_true')
    parser.add_argument('--no-hash', action='store_true', help='check presence and size only (not recommended)')
    args = parser.parse_args(argv)

    device = args.device.resolve()
    try:
        board = tomllib.loads((device / 'board.toml').read_text(encoding='utf-8'))
    except (OSError, tomllib.TOMLDecodeError) as error:
        print(f'check-yudi: cannot read board.toml: {error}', file=sys.stderr)
        return 2
    uefi = args.uefi.resolve() if args.uefi else None
    if uefi is None and board.get('package', {}).get('unixnu'):
        # build-all.sh uses ../uefi-yudi; discovery here is only a convenience.
        candidate = device.parent / 'uefi-yudi'
        if candidate.is_dir():
            uefi = candidate

    if args.firmware_only:
        problems = check_firmware(uefi, board)
        if args.stage_dtb and not problems:
            tree = Path(os.environ.get('UNIXNU_TREE', Path.cwd()))
            problems.extend(stage_boot_dtb(device, uefi, tree))
    else:
        problems = check_inputs(device, board, uefi, args.out,
                                require_seed=not args.skip_seed, dtb=args.dtb,
                                require_kernel=args.require_kernel)
        if args.no_hash:
            problems = [problem for problem in problems if 'SHA-256 mismatch' not in problem]

    size = kernel_args_bytes(board.get('payload', {}).get('kernel_args', []))
    print(f'kernel args: {size}/{ARGS_LIMIT} B ({ARGS_LIMIT - size} B free)')
    if problems:
        print(f'preflight failed with {len(problems)} problem(s):', file=sys.stderr)
        for problem in problems:
            print(f'  - {problem}', file=sys.stderr)
        return 1
    print('preflight OK: required local inputs and boot DTB shape passed')
    if not args.firmware_only and not args.require_kernel:
        print('kernel artifact not checked; use --require-kernel to reject an empty artifact')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
