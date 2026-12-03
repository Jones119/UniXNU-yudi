#!/usr/bin/env python3
"""Build the yudi display archive: houji's built-in IOSurfaceRoot and AppleCLCD.

The sources are the houji port's built-in IOSurface (SweetSurface.cpp) and
IOMobileFramebuffer (SweetFramebuffer.cpp, class AppleCLCD), plus DisplayBoard.cpp
for the hooks they expect, copied from UniXNU-NX769J package/display (commit
841a86a), which took them from the houji port at
c4d962fb22babc434c73d4e1d00147710ab255ec. They are compiled with the kernel's own
compile record, with SWEET defined because the sources are guarded by it.

They replace com.apple.iokit.IOSurface, IOMobileGraphicsFamily, IOGPUFamily and
AppleM2ScalerCSCDriver, which the OS profile leaves out of the kernelcache: the
display nub /arm-io/disp0 (device_type display-subsystem) is matched by
AppleCLCD, which publishes the IOMobileFramebuffer the framework waits for.

Output: build/yudi-display/libYudiDisplay.a, linked by CONFIG_XNU_EXTRA_LD_ARCHIVES.
"""
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or ROOT)
SOURCES = DEVICE / 'package/display'
UNITS = ('SweetSurface.cpp', 'SweetFramebuffer.cpp', 'DisplayBoard.cpp')
OUT = ROOT / 'build/yudi-display'
RECIPE = ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOService.cpo.json'
# The houji sources are written for its own warning set; keep -Werror for what the kernel itself enforces.
QUIET = ['-Wno-unused-parameter', '-Wno-unused-variable', '-Wno-unused-function', '-Wno-unused-but-set-variable',
         '-Wno-sign-compare', '-Wno-missing-field-initializers', '-Wno-c99-designator', '-Wno-reorder-init-list',
         '-Wno-deprecated-enum-enum-conversion', '-Wno-deprecated-anon-enum-enum-conversion',
         '-Wno-unnecessary-virtual-specifier', '-Wno-shadow',
         '-Wno-implicit-fallthrough', '-Wno-unused-private-field', '-Wno-format']


def compile_command(record, source, destination):
    """The IOService compile line with this source and output."""
    arguments, command, index = record['arguments'], [], 0
    while index < len(arguments):
        value = arguments[index]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command.extend(['-o', str(destination)])
            index += 1
        elif value == '-Xclang' and arguments[index + 1].startswith('-W'):
            index += 1
        elif not value.startswith('-W'):
            command.append(value)
        index += 1
    return command + ['-Wall', '-Werror', *QUIET, '-DSWEET=1', '-I', str(SOURCES),
                      '-I', str(ROOT / '.cache/xnu-work/osfmk')]


def main():
    if not RECIPE.is_file():
        raise SystemExit(f'{RECIPE} missing: run from the kernel build tree')
    record = json.loads(RECIPE.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    objects, commands = [], {}
    for unit in UNITS:
        source = SOURCES / unit
        if not source.is_file():
            raise SystemExit(f'{source} missing (UNIXNU_DEVICE={DEVICE})')
        destination = OUT / (Path(unit).stem + '.o')
        command = compile_command(record, source, destination)
        commands[unit] = command
        result = subprocess.run(command, cwd=record['directory'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        (OUT / f'{Path(unit).stem}.log').write_text(result.stdout)
        if result.returncode:
            raise SystemExit(f'{unit}:\n' + result.stdout[-3500:])
        objects.append(destination)
    (OUT / 'compile-commands.json').write_text(json.dumps(commands, indent=2) + '\n')
    archive = OUT / 'libYudiDisplay.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
    print(f'Yudi display: {len(objects)} objects -> {archive}')


if __name__ == '__main__':
    main()
