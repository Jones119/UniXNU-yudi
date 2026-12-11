#!/usr/bin/env python3
"""Build the yudi persistent boot log archive.

ShengUfs opens the last 32 MiB of userdata as a write window when the kernel
boots with log=1 (native_ufs_log_open). scripts/YudiBootLog.cpp is the consumer:
it copies XNU's kernel message ring into that window before launchd runs, every
five seconds afterwards and from the panic path, so a failed boot is read back
through the recovery image's root adbd instead of photographed.

The object is compiled with the kernel's own compile record, the same rule
scripts/build-platform-power.py follows. configs/yudi_defconfig adds the
archive to CONFIG_XNU_EXTRA_LD_ARCHIVES with -Wl,-force_load, because the xnu
hooks reference yudi_log_flush() weakly.

Usage (run by the kernel step):
  build-yudi-boot-log.py [--tree TREE]
"""
import argparse
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/yudi-boot-log'
RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
POLICY_RECORD = 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json'


def fail(message):
    raise SystemExit('build-yudi-boot-log: ' + message)


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, **kwargs):
    return subprocess.run([str(value) for value in command], check=True, **kwargs)


def compile_object(source, obj, record_name, log_name):
    from kernel_target import check_object
    if not source.is_file():
        fail(f'{source} missing')
    record_path = ROOT / record_name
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
                '-Wno-missing-designated-field-initializers']
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (OUT / log_name).write_text(result.stdout + result.stderr)
    if result.returncode != 0:
        fail(f'{source.name} compile failed:\n' + (result.stdout + result.stderr)[-3000:])
    check_object(obj.read_bytes(), source.name)
    return obj


def compile_sources():
    log_obj = compile_object(ROOT / 'scripts/YudiBootLog.cpp',
                             OUT / 'YudiBootLog.o', RECORD, 'compile.log')
    policy_obj = compile_object(ROOT / 'scripts/BootWatchdogPolicy.c',
                                OUT / 'BootWatchdogPolicy.o', POLICY_RECORD,
                                'compile-policy.log')
    return [log_obj, policy_obj]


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
    objects = compile_sources()
    archive = OUT / 'libYudiBootLog.a'
    archive.unlink(missing_ok=True)
    run(['xcrun', 'ar', 'rcs', archive] + objects)
    (OUT / 'build-report.json').write_text(json.dumps({
        'source_sha256': digest(ROOT / 'scripts/YudiBootLog.cpp'),
        'log_config_sha256': digest(ROOT / 'scripts/YudiLogConfig.h'),
        'watchdog_policy_sha256': digest(ROOT / 'scripts/BootWatchdogPolicy.c'),
        'archive_sha256': digest(archive),
        'symbols': ['yudi_log_flush', 'yudi_log_flush_wait', 'yudi_log_start',
                    'sheng_boot_watchdog_policy'],
        'log_window': 'ShengUfs native_ufs_log_open (last 32 MiB of userdata, log=1)',
        'watchdog_policy': 'yudi form; disable-watchdogd=1 writes launchd disabled.plist',
        'runtime_qualified': False,
    }, indent=2) + '\n')
    print(f'PASS: {archive} ({archive.stat().st_size} B)')


if __name__ == '__main__':
    main()
