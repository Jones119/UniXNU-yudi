#!/usr/bin/env python3
"""Locate a brk instruction in an iOS dyld shared cache by its page offset.

The cache slide is 16 KiB aligned, so a runtime pc keeps its low 14 bits: the
low 12 bits of pc are the low 12 bits of the unslid address in the cache. Given
the low bits observed in the kernel log, this enumerates every brk instruction
at that offset inside the executable mappings, then maps each hit to its image.

Read-only: the cache files are opened with ACCESS_READ and never modified.

Usage:
  python3 scripts/find-shared-cache-trap.py --cache-dir out/dsc/cache --lowbits 0x2ec 0xb0c
"""

import argparse
import bisect
import glob
import mmap
import os
import struct

PAGE = 0x4000
BRK_MASK = 0xFFE0001F
BRK_BASE = 0xD4200000
IMAGE_TEXT_ENTRY = 32


def header(buf):
    if buf[:7] != b'dyld_v1':
        return None
    mapping_offset, mapping_count = struct.unpack_from('<II', buf, 0x10)
    mappings = []
    for index in range(mapping_count):
        address, size, file_offset, _max_prot, init_prot = struct.unpack_from(
            '<QQIII', buf, mapping_offset + index * 24)
        mappings.append((address, size, file_offset, init_prot))
    return mappings


def images(main_buf):
    images_text_offset, images_text_count = struct.unpack_from('<QQ', main_buf, 0x88)
    result = []
    for index in range(images_text_count):
        entry = images_text_offset + index * IMAGE_TEXT_ENTRY
        load_address, text_size, path_offset = struct.unpack_from('<QII', main_buf, entry + 16)
        end = main_buf.find(b'\0', path_offset, path_offset + 4096)
        path = main_buf[path_offset:end].decode('utf-8', 'replace') if end > 0 else '-'
        result.append((load_address, text_size, path))
    result.sort()
    return result


def owner(images_list, loads, address):
    index = bisect.bisect_right(loads, address) - 1
    if index < 0:
        return None
    load_address, text_size, path = images_list[index]
    if address >= load_address + text_size:
        return None
    return index, address - load_address, path


def scan(cache_dir, lowbits):
    main_path = os.path.join(cache_dir, 'dyld_shared_cache_arm64')
    with open(main_path, 'rb') as main_file:
        main_buf = mmap.mmap(main_file.fileno(), 0, access=mmap.ACCESS_READ)
        images_list = images(main_buf)
    loads = [entry[0] for entry in images_list]
    print(f'images={len(images_list)}')

    for pattern in ('dyld_shared_cache_arm64', 'dyld_shared_cache_arm64.*'):
        for path in sorted(glob.glob(os.path.join(cache_dir, pattern))):
            name = os.path.basename(path)
            if name.endswith(('.symbols', '.dylddata', '.dyldlinkedit')):
                continue
            if name == 'dyld_shared_cache_arm64':
                continue
            with open(path, 'rb') as cache_file:
                size = os.fstat(cache_file.fileno()).st_size
                if size < PAGE:
                    continue
                buf = mmap.mmap(cache_file.fileno(), 0, access=mmap.ACCESS_READ)
                mappings = header(buf)
                if mappings is None:
                    buf.close()
                    continue
                for address, map_size, file_offset, init_prot in mappings:
                    if not init_prot & 0x4:  # VM_PROT_EXECUTE
                        continue
                    for low in lowbits:
                        first = file_offset + ((low - address) % PAGE)
                        for position in range(first, file_offset + map_size - 3, PAGE):
                            if position + 4 > size:
                                break
                            opcode = struct.unpack_from('<I', buf, position)[0]
                            if opcode & BRK_MASK != BRK_BASE:
                                continue
                            unslid = address + position - file_offset
                            found = owner(images_list, loads, unslid)
                            where = f'{found[2]}+{found[1]:#x}' if found else '?'
                            print(f'low={low:#x} unslid={unslid:#x} opcode={opcode:#x} '
                                  f'imm={(opcode >> 5) & 0xffff:#x} file={name} image={where}')
                buf.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cache-dir', required=True)
    parser.add_argument('--lowbits', nargs='+', required=True, type=lambda v: int(v, 0))
    args = parser.parse_args()
    scan(args.cache_dir, args.lowbits)


if __name__ == '__main__':
    main()
