#!/usr/bin/env python3
"""Dynamically resolve closed-source kext OSMetaClass and vtable addresses
from any uncompressed ARM64 Apple kernelcache (no hardcoded per-OS addresses).

Validated by comparing resolved 17.7.11 addresses against recorded A17 bindings
before trusting 22H374 (or any future iPadOS) output.
"""
import argparse
import json
import pathlib
import struct

DEFAULT_CLASSES = [
    'IOBlockStorageDevice',
    'ApplePMGR',
    'IOAESAccelerator',
    'IOHIDDevice',
]


def parse_segments(data):
    magic = struct.unpack_from('<I', data, 0)[0]
    if magic != 0xfeedfacf:
        raise ValueError(f'expected 64-bit Mach-O (0xfeedfacf), got {hex(magic)}')
    ncmds = struct.unpack_from('<I', data, 16)[0]
    segs = []
    off = 32
    for _ in range(ncmds):
        cmd, cmdsz = struct.unpack_from('<2I', data, off)
        if cmd == 0x19:
            name, va, vsz, fo, fsz = struct.unpack_from('<16s4Q', data, off + 8)
            segs.append((name.rstrip(b'\0').decode('ascii', 'replace'), va, vsz, fo, fsz))
        off += cmdsz
    return segs


def fo_to_va(segs, fo):
    for n, va, vsz, f0, fsz in segs:
        if f0 <= fo < f0 + fsz:
            return va + (fo - f0), n
    return None, None


def va_to_fo(segs, target):
    for n, va, vsz, f0, fsz in segs:
        if va <= target < va + fsz:
            return f0 + (target - va), n
    return None, None


def decode_adrp(w, pc):
    if (w & 0x9f000000) != 0x90000000:
        return None, None
    rd = w & 0x1f
    lo = (w >> 29) & 3
    hi = (w >> 5) & 0x7ffff
    imm = (hi << 2) | lo
    if imm & (1 << 20):
        imm -= 1 << 21
    return rd, (pc & ~0xfff) + (imm << 12)


def decode_add_imm(w):
    if (w & 0xffc00000) != 0x91000000:
        return None, None, None
    return w & 0x1f, (w >> 5) & 0x1f, (w >> 10) & 0xfff


def find_class_string_vas(data, segs, class_name):
    needle = class_name.encode('ascii') + b'\0'
    out = set()
    pos = 0
    while True:
        idx = data.find(needle, pos)
        if idx < 0:
            break
        if idx > 0 and data[idx - 1] == 0:
            va, seg = fo_to_va(segs, idx)
            if seg == '__PRELINK_TEXT':
                out.add(va)
        pos = idx + 1
    return out


def resolve_classes(data, slide, classes):
    segs = parse_segments(data)
    plk_exec = next((s for s in segs if s[0] == '__PLK_TEXT_EXEC'), None)
    if plk_exec is None:
        raise ValueError('kernelcache has no __PLK_TEXT_EXEC segment')
    _, eva, evsz, efo, efsz = plk_exec

    targets = {}
    for cls in classes:
        for va in find_class_string_vas(data, segs, cls):
            targets[va] = cls

    # Find the OSMetaClass::OSMetaClass(gMC, name, super, sizeof) constructor call
    # where x1 points to the class name string and w3 holds sizeof(cls).
    results = {}
    regs = {}
    for o in range(0, efsz, 4):
        pc = eva + o
        w = struct.unpack_from('<I', data, efo + o)[0]
        rd, pg = decode_adrp(w, pc)
        if rd is not None:
            regs[rd] = pg
            continue
        # mov xd, xn (orr x<d>, xzr, x<n>)
        if (w & 0xffe0ffe0) == 0xaa0003e0:
            mrd = w & 0x1f
            mrn = (w >> 16) & 0x1f
            if mrn in regs:
                regs[mrd] = regs[mrn]
            continue
        rd, rn, imm = decode_add_imm(w)
        if rd is not None and rn in regs:
            val = regs[rn] + imm
            regs[rd] = val
            if rd == 1 and val in targets:
                cls = targets[val]
                if cls in results:
                    continue
                gmc = None
                super_mc = None
                obj_size = None
                meta_vt = None
                local = {}
                for a in range(pc - 0x20, pc + 0x28, 4):
                    fo, _ = va_to_fo(segs, a)
                    if fo is None:
                        continue
                    wi = struct.unpack_from('<I', data, fo)[0]
                    lrd, lpg = decode_adrp(wi, a)
                    if lrd is not None:
                        local[lrd] = lpg
                        continue
                    lrd, lrn, limm = decode_add_imm(wi)
                    if lrd is not None and lrn in local:
                        t = local[lrn] + limm
                        local[lrd] = t
                        _, tseg = va_to_fo(segs, t)
                        if lrd == 0 and tseg == '__PRELINK_DATA':
                            gmc = t
                        elif lrd == 2 and tseg == '__PRELINK_DATA':
                            super_mc = t
                        elif lrd == 8 and meta_vt is None and tseg == '__PLK_DATA_CONST':
                            meta_vt = t
                    elif (wi & 0xffe0001f) == 0x52800003 and obj_size is None:
                        obj_size = (wi >> 5) & 0xffff
                if gmc is not None and obj_size is not None and meta_vt is not None:
                    results[cls] = {
                        'unslid_ctor_site': hex(pc),
                        'slid_ctor_site': hex(pc + slide),
                        'sizeof': hex(obj_size),
                        'unslid_gMetaClass': hex(gmc),
                        'slid_gMetaClass': hex(gmc + slide),
                        'unslid_super_gMetaClass': hex(super_mc) if super_mc else None,
                        'slid_super_gMetaClass': hex(super_mc + slide) if super_mc else None,
                        'unslid_meta_vtable': hex(meta_vt),
                        'slid_meta_vtable': hex(meta_vt + slide),
                    }
    return results


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--kernelcache', type=pathlib.Path, required=True)
    p.add_argument('--slide', type=lambda s: int(s, 0), default=0)
    p.add_argument('--class', dest='classes', action='append', help='Class name (repeatable)')
    p.add_argument('--output', type=pathlib.Path)
    args = p.parse_args()

    classes = args.classes or DEFAULT_CLASSES
    data = args.kernelcache.read_bytes()
    res = resolve_classes(data, args.slide, classes)
    payload = {
        'kernelcache': str(args.kernelcache),
        'slide': hex(args.slide),
        'classes': res,
    }
    text = json.dumps(payload, indent=2) + '\n'
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text)
        print(f'Wrote {args.output} ({len(res)}/{len(classes)} classes resolved)')
    else:
        print(text, end='')


if __name__ == '__main__':
    main()
