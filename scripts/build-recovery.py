#!/usr/bin/env python3
"""Build the adb-enabled yudi recovery boot image.

The stock recovery partition stores a header-v4 boot image with no kernel and a
25 MiB lz4-legacy ramdisk. This script takes that ramdisk, makes the recovery's
adbd unauthenticated and root, starts it without the UI, and pairs it with the
stock boot image's kernel so `fastboot boot` has a complete image:

  prop.default            ro.adb.secure 1 -> 0, ro.debuggable 0 -> 1
  system/etc/init/hw/init.rc  starts sys.usb.config=adb on boot

The cpio is edited entry by entry, so every mode, owner and symlink of the
original ramdisk is preserved; only the two files' contents change.

Inputs (both from the OS3.0.6.0.VMHCNXM package, kept in .cache/firmware):
  .cache/firmware/yudi-stock/images/boot.img       (kernel)
  .cache/firmware/yudi-stock/images/recovery.img   (ramdisk)

Usage:
  python3 scripts/build-recovery.py [--boot PATH] [--recovery PATH]
                                    [--rom ROM.tgz] [--output PATH]
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
STOCK = ROOT / '.cache/firmware/yudi-stock/images'
OUT = ROOT / 'build/recovery'
WORK = OUT / 'work'
PAGE = 4096
MAGIC = b'ANDROID!'

ADB_MARKER = b'# yudi: start a root adb in recovery without UI authorization'
ADB_BLOCK = (b'\n' + ADB_MARKER + b'\n'
             b'on boot\n'
             b'    # ro.debuggable=1 alone leaves adbd as shell on a user build;\n'
             b'    # service.adb.root=1 makes it start as root once.\n'
             b'    setprop service.adb.root 1\n'
             b'    setprop sys.usb.config adb\n')


def fail(message):
    raise SystemExit('build-recovery: ' + message)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def align(value, unit=PAGE):
    return (value + unit - 1) // unit * unit


def parse_boot_image(path):
    """Split a header-v3/v4 boot image into its kernel and ramdisk."""
    data = Path(path).read_bytes()
    if data[:8] != MAGIC:
        fail(f'{path}: not an Android boot image')
    kernel_size, ramdisk_size = struct.unpack_from('<2I', data, 8)
    header_version = struct.unpack_from('<I', data, 40)[0]
    if header_version not in (3, 4):
        fail(f'{path}: header version {header_version} is not 3 or 4')
    offset = PAGE
    kernel = data[offset:offset + kernel_size]
    offset += align(kernel_size)
    ramdisk = data[offset:offset + ramdisk_size]
    if len(kernel) != kernel_size or len(ramdisk) != ramdisk_size:
        fail(f'{path}: truncated image')
    return kernel, ramdisk, struct.unpack_from('<I', data, 16)[0], header_version


def write_boot_image(path, kernel, ramdisk, os_version):
    """A header-v4 image with empty cmdline, matching the stock layout."""
    header = bytearray(1584)
    struct.pack_into('<8sIII', header, 0, MAGIC, len(kernel), len(ramdisk), os_version)
    struct.pack_into('<I', header, 20, 1584)          # header_size
    struct.pack_into('<I', header, 40, 4)             # header_version
    struct.pack_into('<I', header, 1580, 4096)        # v4 signature size
    image = bytearray()
    image += header + b'\0' * (PAGE - len(header))
    for part in (kernel, ramdisk):
        image += part + b'\0' * (align(len(part)) - len(part))
    Path(path).write_bytes(image)
    return bytes(image)


def decompress_ramdisk(ramdisk):
    head = ramdisk[:8]
    if head[:4] == b'\x02\x21\x4c\x18' or head[:4] == b'\x04\x22\x4d\x18':
        tool = ['lz4', '-d', '-c']
    elif head[:2] == b'\x1f\x8b':
        tool = ['gzip', '-d', '-c']
    elif head[:6] == b'\xfd7zXZ\x00':
        tool = ['xz', '-d', '-c']
    else:
        fail(f'unknown ramdisk compression {head[:4]!r}')
    result = subprocess.run(tool, input=ramdisk, capture_output=True)
    if result.returncode:
        fail('ramdisk decompression failed: ' + result.stderr.decode('utf-8', 'replace'))
    return result.stdout


def compress_ramdisk(cpio):
    result = subprocess.run(['lz4', '-l', '-c', '-'], input=cpio, capture_output=True)
    if result.returncode:
        fail('ramdisk compression failed: ' + result.stderr.decode('utf-8', 'replace'))
    return result.stdout


def parse_newc(cpio):
    """Return [(fields, name, data)] and the bytes after the trailer."""
    entries = []
    at = 0
    while True:
        if at + 110 > len(cpio):
            fail('cpio: truncated header')
        text = cpio[at:at + 110]
        if text[:6] != b'070701':
            fail(f'cpio: bad magic at {at}')
        values = [int(text[6 + index * 8:14 + index * 8], 16) for index in range(13)]
        fields = dict(zip(('ino', 'mode', 'uid', 'gid', 'nlink', 'mtime', 'filesize',
                           'devmajor', 'devminor', 'rdevmajor', 'rdevminor',
                           'namesize', 'check'), values))
        name_at = at + 110
        name = cpio[name_at:name_at + fields['namesize'] - 1]
        data_at = align(name_at + fields['namesize'], 4)
        data = cpio[data_at:data_at + fields['filesize']]
        if len(name) + 1 != fields['namesize'] or len(data) != fields['filesize']:
            fail(f'cpio: truncated entry {name!r}')
        entries.append((fields, name, data))
        at = align(data_at + fields['filesize'], 4)
        if name == b'TRAILER!!!':
            return entries, cpio[at:]


def build_newc(entries, tail):
    out = bytearray()
    for fields, name, data in entries:
        fields = dict(fields)
        fields['filesize'] = len(data)
        header = b'070701' + b''.join(b'%08x' % fields[key] for key in (
            'ino', 'mode', 'uid', 'gid', 'nlink', 'mtime', 'filesize',
            'devmajor', 'devminor', 'rdevmajor', 'rdevminor', 'namesize', 'check'))
        out += header + name + b'\0'
        out += b'\0' * (align(len(out), 4) - len(out))
        out += data
        out += b'\0' * (align(len(out), 4) - len(out))
    out += tail
    return bytes(out)


def patch_entries(entries):
    changed = []
    for index, (fields, name, data) in enumerate(entries):
        if name == b'prop.default':
            text = data
            secure = text.count(b'\nro.adb.secure=1\n')
            debuggable = text.count(b'\nro.debuggable=0\n')
            if not secure and b'\nro.adb.secure=0\n' not in text:
                fail('prop.default: ro.adb.secure=1 not found')
            if not debuggable and b'\nro.debuggable=1\n' not in text:
                fail('prop.default: ro.debuggable=0 not found')
            text = text.replace(b'\nro.adb.secure=1\n', b'\nro.adb.secure=0\n')
            text = text.replace(b'\nro.debuggable=0\n', b'\nro.debuggable=1\n')
            entries[index] = (fields, name, text)
            changed.append('prop.default: ro.adb.secure=0, ro.debuggable=1 '
                           f'({secure} + {debuggable} lines)')
        elif name == b'system/etc/init/hw/init.rc':
            text = data
            if ADB_MARKER not in text:
                if not text.endswith(b'\n'):
                    text += b'\n'
                text += ADB_BLOCK
                entries[index] = (fields, name, text)
                changed.append('system/etc/init/hw/init.rc: adb on boot')
    if len(changed) != 2:
        fail('expected to patch prop.default and init.rc: ' + repr(changed))
    return changed


def stock_recovery(path, rom):
    if path.is_file():
        return path
    if not rom:
        fail(f'{path} missing; pass --recovery or --rom')
    target = WORK / 'rom'
    target.mkdir(parents=True, exist_ok=True)
    print(f'extracting recovery.img from {rom}')
    subprocess.run(['tar', '-xzf', str(rom), '-C', str(target), '--wildcards',
                    '*/images/recovery.img'], check=True)
    found = next(target.rglob('recovery.img'), None)
    if not found:
        fail('recovery.img not found in the ROM package')
    path.parent.mkdir(parents=True, exist_ok=True)
    shutil.move(str(found), path)
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--boot', type=Path, default=STOCK / 'boot.img')
    parser.add_argument('--recovery', type=Path, default=STOCK / 'recovery.img')
    parser.add_argument('--rom', type=Path,
                        help='OS3.0.6.0.VMHCNXM package: extract recovery.img if missing')
    parser.add_argument('--output', type=Path, default=OUT / 'recovery-boot.img')
    args = parser.parse_args()

    for tool in ('lz4', 'tar'):
        if not shutil.which(tool):
            fail(f'{tool} not found on PATH')
    recovery_path = stock_recovery(args.recovery, args.rom)
    if not args.boot.is_file():
        fail(f'{args.boot} missing')

    kernel, _, _, _ = parse_boot_image(args.boot)
    _, ramdisk, os_version, _ = parse_boot_image(recovery_path)
    cpio = decompress_ramdisk(ramdisk)
    entries, tail = parse_newc(cpio)
    changed = patch_entries(entries)
    patched = build_newc(entries, tail)
    compressed = compress_ramdisk(patched)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    image = write_boot_image(args.output, kernel, compressed, os_version)
    args.recovery.parent.mkdir(parents=True, exist_ok=True)
    report = {
        'boot_sha256': digest(args.boot.read_bytes()),
        'recovery_sha256': digest(recovery_path.read_bytes()),
        'kernel_bytes': len(kernel),
        'ramdisk_bytes': len(compressed),
        'image_bytes': len(image),
        'image_sha256': digest(image),
        'patches': changed,
        'header_version': 4,
        'page_size': PAGE,
    }
    (args.output.parent / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
    for line in changed:
        print('patch: ' + line)
    print(f'image: {args.output} ({len(image)} B)')
    print(f'sha256: {report["image_sha256"]}')


if __name__ == '__main__':
    main()
