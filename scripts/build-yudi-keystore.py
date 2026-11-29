#!/usr/bin/env python3
"""Build the yudi AppleKeyStore board glue archive.

drivers/AppleKeyStoreState implements the IOKit service libaks matches, but its
six platform hooks (enabled, lock state, identity, counters) belong to the board.
scripts/YudiKeyStore.cpp supplies them and publishes the service before launchd
runs; the kernel patch yudi-aks-publish.patch calls yudi_aks_run() weakly.

The object is compiled with the kernel's own C++ compile record, the same rule
scripts/build-yudi-boot-log.py follows. configs/yudi_defconfig adds the archive
to CONFIG_XNU_EXTRA_LD_ARCHIVES with -Wl,-force_load, because the xnu hook
references yudi_aks_run() weakly.

Usage (run by the kernel step):
  build-yudi-keystore.py [--tree TREE]
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-keystore'
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOService.cpo.json'


def fail(message):
    raise SystemExit('build-yudi-keystore: ' + message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, **kwargs):
    return subprocess.run([str(value) for value in command], check=True, **kwargs)


def compile_source():
    from kernel_target import check_object
    source = ROOT / 'scripts/YudiKeyStore.cpp'
    if not source.is_file():
        fail(f'{source} missing')
    obj = OUT / 'YudiKeyStore.o'
    record_path = ROOT / RECORD
    if not record_path.is_file():
        fail(f'{record_path} missing; build the kernel once first')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    command, index, arguments = [], 0, record['arguments']
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(obj)]
            index += 1
        elif value == '-Xclang' and index + 1 < len(arguments) and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    command += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-c99-designator', '-Wno-reorder-init-list',
                '-Wno-deprecated-enum-enum-conversion',
                '-Wno-missing-designated-field-initializers',
                '-Wno-unnecessary-virtual-specifier']
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / 'compile.log').write_text(result.stdout + result.stderr)
    if result.returncode != 0:
        fail('YudiKeyStore compile failed:\n' + (result.stdout + result.stderr)[-3000:])
    check_object(obj.read_bytes(), source.name)
    return obj


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=ROOT)
    args = parser.parse_args()
    tree = args.tree.resolve()
    if tree != ROOT:
        fail(f'this archive only builds in its own tree ({ROOT})')
    sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
    sys.path.insert(0, str(ROOT / 'scripts'))
    OUT.mkdir(parents=True, exist_ok=True)
    obj = compile_source()
    archive = OUT / 'libYudiKeyStore.a'
    archive.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', archive, obj])
    (OUT / 'build-report.json').write_text(json.dumps({
        'source_sha256': digest(ROOT / 'scripts/YudiKeyStore.cpp'),
        'archive_sha256': digest(archive),
        'symbols': ['yudi_aks_run', 'native_aks_state_enabled', 'native_aks_lock_state',
                    'native_aks_device_id', 'native_aks_opened', 'native_aks_call',
                    'native_keyevents_open_refused'],
        'boot_arguments': ['aks=1', 'aks-sls=3'],
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
