#!/usr/bin/env python3
"""Build the yudi boot-progress archive (Stage 7 checkpoint record).

scripts/YudiPersist.cpp implements the boot_progress_* symbols that XNU's
zzz-boot-progress.patch calls. XNU_BOOT_PROGRESS is enabled by
CONFIG_XNU_BOOT_PROGRESS=y; boot_progress_stage() writes a kernel log line, and
the persistent log keeps the last checkpoint (launchd, SystemOS and Data mounts).

Usage (run by the kernel step):
  build-yudi-persist.py [--tree TREE] [--check]
"""
import argparse
import hashlib
import json
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-persist'
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'


def fail(message):
    raise SystemExit('build-yudi-persist: ' + message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    parser.add_argument('--check', action='store_true', help='only report the input')
    args = parser.parse_args()
    tree = args.tree.resolve()
    if tree != ROOT:
        fail(f'this archive only builds in its own tree ({ROOT})')
    record_path = ROOT / RECORD
    if not record_path.is_file():
        fail(f'{record_path} missing; build the kernel once first')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    source = ROOT / 'scripts/YudiPersist.cpp'
    if not source.is_file():
        fail(f'{source} missing')
    if args.check:
        print(f'PASS: {source.name}, record {Path(RECORD).name}')
        return
    OUT.mkdir(parents=True, exist_ok=True)
    output = OUT / 'YudiPersist.o'
    arguments, command, index = record['arguments'], [record['arguments'][0]], 1
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(output)]
            index += 1
        elif value in ('-MF', '-MT', '-MQ', '-MJ'):
            index += 1
        elif value in ('-MD', '-MMD', '-MP'):
            pass
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion',
                '-Wno-unnecessary-virtual-specifier', '-Wno-deprecated-declarations',
                '-Wno-deprecated-volatile', '-Wno-ignored-attributes',
                '-Wno-missing-designated-field-initializers']
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / 'YudiPersist.log').write_text(result.stdout + result.stderr)
    if result.returncode:
        fail('compile failed:\n' + (result.stdout + result.stderr)[-4000:])
    archive = OUT / 'libYudiPersist.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), str(output)], check=True)
    (OUT / 'build-report.json').write_text(json.dumps({
        'source': {source.name: digest(source)},
        'object': {output.name: digest(output)},
        'archive_sha256': digest(archive),
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
