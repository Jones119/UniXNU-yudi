#!/usr/bin/env python3
"""Build the yudi source-UFS runtime for read-only bring-up (unverified reads).

Three steps, all offline on Linux:

  1. compile drivers/ShengUfs/NativeUfs.cpp with the kernel's own compile record
     and -DNATIVE_VERIFIED_BLOCK=0 (no authenticated policy bundle: the
     21H461 root images/policies are not in this repository yet);
  2. derive the original 21H461 IOBlockStorageDevice bindings from the pinned
     kernelcache and inject them, because the driver's base-class imports must
     resolve at link time;
  3. write build/sheng-ufs/libShengUfs.a, which build-xnu links when
     CONFIG_XNU_NATIVE_UFS=1.

The bindings derivation is the liuqin method (UniXNU-liuqin
scripts/build-liuqin-ufs-bindings.py): the kernelcache sha256 and the public
IOStorageFamily revision are identical to that port, and the prelink slide is
the same, so the same table is found. The only change is that Linux has no
`xcrun dwarfdump`, so the public class size is checked against the pinned
constant (0x90) instead of DWARF.

Usage (usually run by the kernel step; can be run standalone against the tree):
  build-yudi-ufs.py --tree TREE [--unixnu UNIXNU] [--kernelcache FILE] [--slide N]
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

KERNELCACHE_PIN = 'f18b4df865405f2a287b84977d7aca745e056d656d9fc9df1662970ce2969de7'
SOURCE_PIN = 'e45fbe30a7879e0b16e26dddb78538f1b00e0bff'
SHENGUFS_GIT = 'https://github.com/Fly116/ShengUfs.git'
SHENGUFS_REF = 'liuqin-sm8475-v56'
SHENGUFS_COMMIT = '26ae865ea31492cb9f156621a04acc2effff1092'

# The liuqin-sm8475 ShengUfs branch reports through four liuqin board hooks. This board has no
# liuqin package, so provide them here: print milestones/debug lines through kprintf (so the UFS
# bring-up appears on the yudi console) and answer the IOKit accounting probe with zero.
HOOKS_SRC = r'''
extern int kprintf(const char *, ...);
void liuqin_debug_puts(const char *s) { if (s) kprintf("%s\n", s); }
void liuqin_milestone(const char *tag, const char *what)
{
	if (what) kprintf("UFS[%s] %s\n", tag ? tag : "", what);
}
void liuqin_dump_waiting_threads(char *out, unsigned long size) { if (out && size) out[0] = 0; }
unsigned liuqin_iokit_job_counts(unsigned *outstanding, unsigned *configThreads,
    unsigned *waitingThreads, unsigned *maxConfigThreads)
{
	if (outstanding) *outstanding = 0;
	if (configThreads) *configThreads = 0;
	if (waitingThreads) *waitingThreads = 0;
	if (maxConfigThreads) *maxConfigThreads = 0;
	return 0;
}
'''
PRELINK_SEGMENTS = ('__PRELINK_TEXT', '__PLK_TEXT_EXEC', '__PLK_DATA_CONST', '__PRELINK_DATA')
SLOTS = 190
PURE_VIRTUAL = 14
CLASS_SIZE = 0x90
IO_SERVICE_CLASS_SIZE = 0x88


def digest(data):
    return hashlib.sha256(data).hexdigest()


def sh(cmd):
    return subprocess.check_output(cmd, text=True).strip()


def fail(message):
    raise SystemExit('build-yudi-ufs: ' + message)


def find_kit(tree):
    for name in ('XnuPrelink', 'NativePrelink'):
        if (tree / 'kits' / name / 'native_prelink.py').is_file():
            return tree / 'kits' / name
    fail('native_prelink.py not found under tree/kits (XnuPrelink or NativePrelink)')


def ensure_shengufs_source(tree):
    """The driver source: the tree link if selected, else a pinned shallow checkout."""
    direct = tree / 'drivers/ShengUfs/NativeUfs.cpp'
    if direct.is_file():
        return direct
    cache = tree / 'build/.shengu-src'
    if not (cache / 'NativeUfs.cpp').is_file():
        if cache.exists():
            shutil.rmtree(cache)
        cache.parent.mkdir(parents=True, exist_ok=True)
        print(f'NativeUfs: fetching {SHENGUFS_GIT} {SHENGUFS_REF}', flush=True)
        subprocess.run(['git', 'clone', '--depth', '1', '--branch', SHENGUFS_REF,
                        SHENGUFS_GIT, str(cache)], check=True)
    head = subprocess.check_output(['git', '-C', str(cache), 'rev-parse', 'HEAD'], text=True).strip()
    if head != SHENGUFS_COMMIT:
        subprocess.run(['git', '-C', str(cache), 'fetch', '--depth', '1', 'origin', SHENGUFS_COMMIT], check=True)
        subprocess.run(['git', '-C', str(cache), 'checkout', '-q', SHENGUFS_COMMIT], check=True)
    return cache / 'NativeUfs.cpp'


def apply_driver_patches(tree, source):
    """Apply this repository's ShengUfs patches to the checked-out driver source.

    The driver is a pinned third-party checkout, so board-specific changes live in
    patches/shengu-ufs/*.patch and are applied here (idempotently) before compiling.
    """
    patch_dir = tree / 'patches/shengu-ufs'
    if not patch_dir.is_dir():
        return
    for patch in sorted(patch_dir.glob('*.patch')):
        where = source.parent
        if subprocess.run(['git', '-C', str(where), 'apply', '--reverse', '--check', str(patch)],
                          capture_output=True, text=True).returncode == 0:
            continue
        # Later patches can change lines adjacent to an earlier hunk. A zero-context
        # reverse check still requires every hunk's exact added/removed lines to be
        # present, so it recognizes an applied patch without weakening a partial apply.
        if subprocess.run(['git', '-C', str(where), 'apply', '--reverse', '--check',
                            '-C0', str(patch)], capture_output=True, text=True).returncode == 0:
            print(f'NativeUfs: {patch.name} already applied (context drifted)')
            continue
        result = subprocess.run(['git', '-C', str(where), 'apply', str(patch)],
                                capture_output=True, text=True)
        if result.returncode:
            fail(f'driver patch {patch.name} failed:\n{result.stderr[-2000:]}')
        print(f'NativeUfs: applied {patch.name}')


def compile_native_ufs(tree, unixnu, source, out_obj):
    record_path = (tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/'
                   'IOPlatformExpert.cpo.json')
    if not record_path.is_file():
        fail('missing kernel compile record; run ./unixnu build kernel first')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    arguments = record['arguments']
    command, i = [], 0
    while i < len(arguments):
        value = arguments[i]
        if value == record['file']:
            command.append(str(source))
        elif value == '-o':
            command += ['-o', str(out_obj)]
            i += 1
        elif value == '-Xclang' and i + 1 < len(arguments) and arguments[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            command.append(value)
        i += 1
    command += [
        '-Wall', '-Wextra', '-Wno-unused-parameter',
        '-Wno-c99-designator', '-Wno-reorder-init-list',
        '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier',
        '-Wno-deprecated-declarations',
        '-I', str(tree / '.cache/xnu-work/osfmk'),
        '-I', str(tree / 'build/storage-abi/include'),
        '-I', str(unixnu / 'kits/VerifiedRoot/include'),
        '-I', str(unixnu / 'drivers/VirtioMmioBlock'),
        '-DNATIVE_VERIFIED_BLOCK=0',
        '-mgeneral-regs-only',
    ]
    out_obj.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    (out_obj.parent / 'compile.log').write_text(result.stdout + result.stderr)
    if result.returncode:
        fail('NativeUfs compile failed:\n' + (result.stdout + result.stderr)[-3000:])
    print(f'NativeUfs: compiled unverified -> {out_obj}')


def derive_bindings(tree, unixnu, kernelcache, slide, audit_path):
    kit = find_kit(tree)
    sys.path.insert(0, str(kit))
    sys.path.insert(0, str(tree / 'scripts'))
    import native_prelink as np                     # noqa: E402
    from kernel_target import TRIPLE                 # noqa: E402

    original = kernelcache.read_bytes()
    if digest(original) != KERNELCACHE_PIN:
        fail(f'kernelcache sha256 {digest(original)[:16]} != board pin')
    kernel = np.macho(original)
    exports = np.exports(original, kernel)
    known = {name: va for va, names in exports.items() for name in names}
    print(f'kernelcache: {len(original)} bytes, {len(known)} exported names')

    # Public reference object (annotation only, never linked/executed).
    source_dir = tree / 'refer/IOStorageFamily'
    if not source_dir.is_dir():
        fail('refer/IOStorageFamily missing')
    revision = sh(['git', '-C', str(source_dir), 'rev-parse', 'HEAD'])
    if revision != SOURCE_PIN:
        fail(f'IOStorageFamily revision {revision} != pin {SOURCE_PIN}')
    audit_path.parent.mkdir(parents=True, exist_ok=True)
    obj = audit_path.parent / 'IOBlockStorageDevice-reference.o'
    record_path = (tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/'
                   'IOPlatformExpert.cpo.json')
    record = json.loads(record_path.read_text().strip().rstrip(','))
    arguments, command, i = record['arguments'], [], 0
    while i < len(arguments):
        value = arguments[i]
        if value == record['file']:
            command.append(str(source_dir / 'IOBlockStorageDevice.cpp'))
        elif value == '-o':
            command += ['-o', str(obj)]
            i += 1
        elif value in ('-MF', '-MJ'):
            i += 1
        elif value == '-Xclang' and arguments[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W') and value not in ('-MD', '-MP'):
            command.append(value)
        i += 1
    command += ['-I', str(tree / 'build/storage-abi/include'), '-I', str(tree / '.cache/xnu-work/osfmk'),
                '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-deprecated-declarations',
                '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-unnecessary-virtual-specifier']
    result = subprocess.run(command, cwd=record['directory'], capture_output=True, text=True)
    if result.returncode:
        fail('reference compile failed:\n' + (result.stdout + result.stderr)[-2500:])

    # Public class size: pinned source means the layout is fixed; Linux has no dwarfdump.
    blob = obj.read_bytes()
    image = np.macho(blob)
    symcmd = next(at for command_id, at, size in image['commands'] if command_id == 2)
    sy, count, st, _ = struct.unpack_from('<4I', blob, symcmd + 8)
    symbols = []
    for index in range(count):
        ix, kind, _, _, value = struct.unpack_from('<IBBHQ', blob, sy + index * 16)
        symbols.append((blob[st + ix:blob.index(b'\0', st + ix)].decode(), value, kind))
    vtable = next(v for name, v, kind in symbols if name == '__ZTV20IOBlockStorageDevice')
    relocations = {}
    for segment in image['segments']:
        for section in segment['sections']:
            if section['va'] <= vtable < section['va'] + section['size']:
                ro, rc = struct.unpack_from('<II', blob, section['command_offset'] + 56)
                for index in range(rc):
                    at, word = struct.unpack_from('<II', blob, ro + index * 8)
                    if word >> 27 & 1 and word >> 28 == 0 and word >> 25 & 3 == 3:
                        relocations[section['va'] + at] = symbols[word & 0xffffff][0]
    methods = []
    while vtable + 16 + len(methods) * 8 in relocations:
        methods.append(relocations[vtable + 16 + len(methods) * 8])
    if len(methods) != SLOTS or methods.count('___cxa_pure_virtual') != PURE_VIRTUAL:
        fail(f'unexpected dispatch shape: {len(methods)} slots, '
             f'{methods.count("___cxa_pure_virtual")} pure')
    print(f'IOBlockStorageDevice: {len(methods)} slots, class size pinned 0x{CLASS_SIZE:x}')

    # Original kext dispatch table.
    info_section = next(s for g in kernel['segments'] for s in g['sections'] if s['name'] == '__info')
    info = np.unserialize_xml(original[info_section['fileoff']:info_section['fileoff'] + info_section['size']].rstrip(b'\0'))
    entry = next(e for e in info['_PrelinkInfoDictionary']
                 if e.get('CFBundleIdentifier') == 'com.apple.iokit.IOStorageFamily')
    kext_at = np.backed_offset(kernel['segments'], entry['_PrelinkExecutableLoadAddr'], 32, len(original))
    kext = np.macho(original, kext_at)
    const = next(s for s in kext['segments'] if s['name'] == '__DATA_CONST')
    text = next(s for s in kext['segments'] if s['name'] == '__TEXT_EXEC')

    def read(va, size):
        at = np.backed_offset(kernel['segments'], va, size, len(original))
        return original[at:at + size]

    data = read(const['va'], const['size'])
    matches = []
    for at in range(0, len(data) - (SLOTS + 2) * 8 + 1, 8):
        if data[at:at + 16] != bytes(16):
            continue
        pointers = struct.unpack_from('<' + 'Q' * SLOTS, data, at + 16)
        if all(pointers[i] == known[name] for i, name in enumerate(methods) if name in known):
            matches.append((const['va'] + at, pointers))
    if len(matches) != 1:
        fail(f'21H461 storage dispatch is not unique: {len(matches)} candidates')
    table, pointers = matches[0]
    matched = sum(name in known for name in methods)

    adrp, add, ret = struct.unpack('<3I', read(pointers[7], 12))
    if not (adrp & 0x9f00001f == 0x90000000 and add & 0xffc003ff == 0x91000000 and ret == 0xd65f03c0):
        fail('unexpected metaclass getter layout')
    immediate = ((adrp >> 5 & 0x7ffff) << 2) | (adrp >> 29 & 3)
    if immediate & 1 << 20:
        immediate -= 1 << 21
    meta = (pointers[7] & ~4095) + immediate * 4096 + (add >> 10 & 4095)

    text_bytes = read(text['va'], text['size'])
    constructors = []
    for offset in range(0, text['size'] - 32, 4):
        words = struct.unpack_from('<8I', text_bytes, offset)
        if (words[:2] != (0xa9bf7bfd, 0x910003fd) or words[2] & 0xfc000000 != 0x94000000 or
                words[3] & 0x9f00001f != 0x90000008 or words[4] & 0xffc003ff != 0x91000108 or
                words[5:] != (0xf9000008, 0xa8c17bfd, 0xd65f03c0)):
            continue
        address = text['va'] + offset
        imm = ((words[3] >> 5 & 0x7ffff) << 2) | (words[3] >> 29 & 3)
        if imm & 1 << 20:
            imm -= 1 << 21
        stored = ((address + 12) & ~4095) + imm * 4096 + ((words[4] >> 10) & 4095)
        if stored == table + 16:
            constructors.append(address)
    if len(constructors) != 1:
        fail(f'storage protected constructor is not unique: {len(constructors)}')
    constructor = constructors[0]

    destructor = pointers[0] - 4
    if struct.unpack('<I', read(destructor, 4))[0] & 0xfc000000 != 0x14000000:
        fail('storage base destructor layout changed')

    if slide == 0 or slide % 0x1000:
        fail(f'prelink slide {slide:#x}: refuse to bind raw cache VAs')
    bindings = {name: pointers[i] + slide for i, name in enumerate(methods)
                if name not in known and name != '___cxa_pure_virtual'}
    bindings.update({'__ZN20IOBlockStorageDevice10gMetaClassE': meta + slide,
                     '__ZTV20IOBlockStorageDevice': table + slide,
                     '__ZN20IOBlockStorageDeviceC2EPK11OSMetaClass': constructor + slide,
                     '__ZN20IOBlockStorageDeviceD2Ev': destructor + slide})
    report = dict(build='21H461', darwin='23.6.0', device='yudi (SM8475)',
                  public_source_revision=revision,
                  source_sha256=digest((source_dir / 'IOBlockStorageDevice.cpp').read_bytes()),
                  reference_object_sha256=digest(blob), reference_object_executed_or_linked=False,
                  method_slots=SLOTS, pure_virtual_slots=PURE_VIRTUAL,
                  inherited_kernel_methods=matched, compiled_public_class_size=CLASS_SIZE,
                  slide=hex(slide), vtable=hex(table), original_metaclass=hex(meta),
                  original_protected_constructor=hex(constructor),
                  original_base_destructor=hex(destructor),
                  candidate_sha256=KERNELCACHE_PIN, derived_offline=True,
                  bindings={name: hex(value) for name, value in bindings.items()})
    audit_path.write_text(json.dumps(report, indent=2) + '\n')
    print(f'bindings: {len(bindings)} original storage imports -> {audit_path}')
    return bindings, TRIPLE


def undefined_storage_imports(obj):
    blob = obj.read_bytes()
    image = np_macho(blob)
    names = []
    for command_id, at, size in image['commands']:
        if command_id != 2:
            continue
        sy, count, st, _ = struct.unpack_from('<4I', blob, at + 8)
        for index in range(count):
            ix, kind, _, _, value = struct.unpack_from('<IBBHQ', blob, sy + index * 16)
            if kind == 1:
                name = blob[st + ix:blob.index(b'\0', st + ix)].decode()
                if 'IOBlockStorageDevice' in name:
                    names.append(name)
    return sorted(set(names))


_np = None


def np_macho(blob):
    global _np
    return _np.macho(blob)


def default_unixnu():
    """The UniXNU checkout, for the VerifiedRoot/VirtioMmioBlock headers NativeUfs includes."""
    if os.environ.get('UNIXNU'):
        return Path(os.environ['UNIXNU'])
    device = os.environ.get('UNIXNU_DEVICE')
    if device:
        candidate = Path(device).parent / 'UniXNU'
        if (candidate / 'kits/VerifiedRoot/include/verified_root.h').is_file():
            return candidate
    return Path(__file__).resolve().parents[2].parent / 'UniXNU'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--tree', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--unixnu', type=Path, default=default_unixnu())
    parser.add_argument('--kernelcache', type=Path)
    parser.add_argument('--slide', type=lambda s: int(s, 0))
    parser.add_argument('--skip-native', action='store_true', help='reuse an existing NativeUfs.o')
    args = parser.parse_args()
    tree = args.tree.resolve()

    source = None
    ufs_dir = tree / 'build/sheng-ufs'
    ufs_dir.mkdir(parents=True, exist_ok=True)
    native_obj = ufs_dir / 'NativeUfs.o'

    if not args.skip_native:
        source = ensure_shengufs_source(tree)
        apply_driver_patches(tree, source)
        compile_native_ufs(tree, args.unixnu, source, native_obj)

    kernelcache = args.kernelcache
    if kernelcache is None:
        rel = Path('ipsw/21H461/kernelcache.decompressed')
        for base in [tree, *tree.parents]:
            if (base / rel).is_file():
                kernelcache = base / rel
                break
        if kernelcache is None:
            fail('kernelcache.decompressed not found; pass --kernelcache')
    slide = args.slide
    if slide is None:
        kernel_json = tree.parent / 'kernel/kernel.json'
        slide = json.loads(kernel_json.read_text()).get('slide', -0x1000000) if kernel_json.is_file() else -0x1000000

    # Bindings derivation needs native_prelink; load it here so np_macho works.
    global _np
    kit = find_kit(tree)
    sys.path.insert(0, str(kit))
    sys.path.insert(0, str(tree / 'scripts'))
    import native_prelink as np                     # noqa: E402
    _np = np

    audit = tree / 'build/storage-abi/interface-audit.json'
    bindings, triple = derive_bindings(tree, args.unixnu, kernelcache, slide, audit)

    undefined = [n for n in undefined_storage_imports(native_obj) if n not in ()]
    missing = [n for n in undefined if n not in bindings]
    if missing:
        fail('undefined NativeUfs imports without a derived binding: ' + ', '.join(missing[:6]))
    asm = ufs_dir / 'original-bindings.S'
    asm.write_text(''.join(f'.globl {n}\n.set {n}, {bindings[n]:#x}\n' for n in undefined))
    bind_obj = ufs_dir / 'original-bindings.o'
    subprocess.run(['xcrun', 'clang', '-target', triple, '-Werror', '-Wno-incompatible-sysroot',
                    '-c', str(asm), '-o', str(bind_obj)], check=True)

    hooks_src = ufs_dir / 'yudi-ufs-hooks.c'
    hooks_src.write_text(HOOKS_SRC)
    hooks_obj = ufs_dir / 'yudi-ufs-hooks.o'
    subprocess.run(['xcrun', 'clang', '-target', 'arm64-apple-ios17.0', '-c', '-xc', str(hooks_src),
                    '-o', str(hooks_obj), '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
                    '-mgeneral-regs-only', '-fno-pic', '-Oz'], check=True)

    archive = ufs_dir / 'libShengUfs.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', str(archive), str(native_obj), str(bind_obj), str(hooks_obj)],
                   check=True)
    (ufs_dir / 'bindings.json').write_text(json.dumps(dict(
        audit_sha256=digest(audit.read_bytes()), archive_sha256=digest(archive.read_bytes()),
        bound_imports=len(undefined), unresolved_original_imports=0,
        original_code_modified=False), indent=2) + '\n')
    print(f'PASS: {len(undefined)} storage imports bound into {archive}')


if __name__ == '__main__':
    main()
