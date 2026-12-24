#!/usr/bin/env python3
"""Link all yudi driver archives into the Darwin 24.6.0 (xnu-11417.140.69) kernel.

Produces mach.development.yudi.with_archives (Mach-O 64-bit arm64, NOUNDEFS|PIE)
with zero duplicate symbols and zero undefined symbols using 1:1 Darwin 23 -> 24
kernel symbol aliases. Leaves 17.7.11 (21H461) outputs untouched.
"""
import hashlib
import os
import pathlib
import subprocess

DEV = pathlib.Path(__file__).resolve().parents[2]
WORK = DEV.parent.parent
OUT_ROOT = pathlib.Path(os.environ.get('UNIXNU_OUT', str(WORK / 'out')))
OBJ_DIR = OUT_ROOT / 'yudi/ipados-18.7.10-22H374/xnu-obj-ios/obj/DEVELOPMENT_ARM64_YUDI'
LINK_DIR = OBJ_DIR / 'mach.development.yudi.link'
FAKEROOT = OUT_ROOT / 'yudi/ipados-18.7.10-22H374/fakeroot'
A17 = OUT_ROOT / 'yudi/ipados-17.7.11-21H461/yudi/tree/build'
TOOLCHAIN = pathlib.Path(os.environ.get('UNIXNU_TOOLCHAIN', '/opt/unixnu-linux'))
CLANG = TOOLCHAIN / 'CommandLineTools/usr/bin/clang'

ALIASES_SRC = """/* 1:1 Darwin 23 -> Darwin 24 symbol aliases for linking yudi driver archives. */
.text
.globl _IOMallocData
.set _IOMallocData, _IOMallocData_external

.globl _kalloc_type_impl
.set _kalloc_type_impl, _kalloc_type_impl_internal

.globl _kfree_type_impl
.set _kfree_type_impl, _kfree_type_impl_internal

.globl _mach_vm_allocate
.set _mach_vm_allocate, _mach_vm_allocate_kernel

.globl _mach_vm_map
.set _mach_vm_map, _mach_vm_map_kernel

.globl _mach_vm_remap
.set _mach_vm_remap, _mach_vm_remap_external

.globl _processor_start
.set _processor_start, _processor_start_from_kext

.globl _vm_allocate
.set _vm_allocate, _vm_allocate_external

.globl _vm_fault
.set _vm_fault, _vm_fault$XNU_INTERNAL

.globl _vm_map
.set _vm_map, _mach_vm_map_kernel

.globl _vm_map_create
.set _vm_map_create, _vm_map_create_external

/* Weak fallbacks only until full rebuild with platform-sleep-hook + yudi-log-byte-count. */
.globl _arm64_platform_sleep_hook
.data
.align 3
_arm64_platform_sleep_hook:
	.quad 0
.globl _yudi_log_produced_bytes
_yudi_log_produced_bytes:
	.quad 0
.globl _yudi_log_stream_buffer
_yudi_log_stream_buffer:
	.quad 0
"""

CORE_ARCHIVES = [
    'armdt-platform/libArmDTPlatform.a',
    'armcpu/libArmCpu.a',
    'software-aes/libSoftwareAES.a',
    'ram-block/libRamBlock.a',
    'sheng-ufs/libShengUfs.a',
    'sheng-platform-power/libShengPlatformPower.a',
    'yudi-boot-log/libYudiBootLog.a',
    'mockfs-fixture/libmockfs_fixture.a',
    'libpthread-kernel/libpthread_kernel.a',
    'apple-key-store-state/libAppleKeyStoreState.a',
    'yudi-keystore/libYudiKeyStore.a',
    'yudi-crash-log/libYudiCrashLog.a',
    'yudi-backlight/libYudiBacklight.a',
    'yudi-persist/libYudiPersist.a',
    'yudi-touch/libYudiTouch.a',
    'yudi-spi/libYudiSpi.a',
    'yudi-keyboard/libYudiKeyboard.a',
    'yudi-rsc-runtime/libYudiRscRuntime.a',
    'yudi-cx-runtime/libYudiCxRuntime.a',
    'yudi-gpu-power-probe/libYudiGpuPowerProbe.a',
    'yudi-gpu-clock-probe/libYudiGpuClockProbe.a',
]


def main():
    env = {
        'PATH': f'{TOOLCHAIN / "CommandLineTools/usr/bin"}:{TOOLCHAIN / "bin"}:/usr/bin:/bin',
        'DARWIN_TRIPLE': 'arm64-apple-ios18.0',
        'CROSS_EXTRA_FLAGS': '-mllvm -disable-atexit-based-global-dtor-lowering',
        'LC_ALL': 'C',
    }
    aliases_s = OBJ_DIR / 'darwin24_archive_aliases.S'
    aliases_o = OBJ_DIR / 'darwin24_archive_aliases.o'
    aliases_s.write_text(ALIASES_SRC)
    subprocess.run([str(CLANG), '-arch', 'arm64', '-c', str(aliases_s), '-o', str(aliases_o)], env=env, check=True)

    out_kernel = OBJ_DIR / 'mach.development.yudi.with_archives'
    cmd = [
        str(CLANG),
        '-Wl,-arch,arm64',
        '-Wl,-platform_version,ios,18.0,18.0',
        '-mkernel', '-nostdlib', '-static',
        '-Wl,-e,__start',
        '-Wl,-pie',
        '-Wl,-segalign,0x4000',
        '-Wl,-segaddr,__TEXT,0xfffffff007004000',
        '-Wl,-sectcreate,__TEXT,__info_plist,/dev/null',
        '-Wl,-sectcreate,__PRELINK_TEXT,__text,/dev/null',
        '-Wl,-sectcreate,__PRELINK_INFO,__info,/dev/null',
        '-Wl,-sectcreate,__PLK_TEXT_EXEC,__text,/dev/null',
        '-Wl,-sectcreate,__PRELINK_DATA,__data,/dev/null',
        '-Wl,-sectcreate,__PLK_DATA_CONST,__data,/dev/null',
        '-Wl,-sectcreate,__PLK_LLVM_COV,__llvm_covmap,/dev/null',
        '-Wl,-sectcreate,__PLK_LINKEDIT,__data,/dev/null',
        '-Wl,-image_base,0xfffffff007004000',
        '-Wl,-pagezero_size,0x0',
        '-Wl,-headerpad,152',
        '-Wl,-unexported_symbol,_IOMallocData',
        '-Wl,-unexported_symbol,_kalloc_type_impl',
        '-Wl,-unexported_symbol,_kfree_type_impl',
        '-Wl,-unexported_symbol,_mach_vm_allocate',
        '-Wl,-unexported_symbol,_mach_vm_map',
        '-Wl,-unexported_symbol,_mach_vm_remap',
        '-Wl,-unexported_symbol,_processor_start',
        '-Wl,-unexported_symbol,_vm_allocate',
        '-Wl,-unexported_symbol,_vm_fault',
        '-Wl,-unexported_symbol,_vm_map',
        '-Wl,-unexported_symbol,_vm_map_create',
        '-o', str(out_kernel),
        f'-Wl,-force_load,{LINK_DIR / "mach.development.yudi.a"}',
        str(aliases_o),
        str(FAKEROOT / 'usr/local/lib/kernel/libcc_kext.a'),
        str(FAKEROOT / 'usr/local/lib/kernel/libfirehose_kernel.a'),
        str(A17 / 'corecrypto-2023/libcorecrypto_kernel_noasm.a'),
    ]
    for rel in CORE_ARCHIVES:
        cmd.append(f'-Wl,-force_load,{A17 / rel}')

    subprocess.run(cmd, cwd=str(OBJ_DIR), env=env, check=True)
    digest = hashlib.sha256(out_kernel.read_bytes()).hexdigest()
    print(f'OK: {out_kernel} ({out_kernel.stat().st_size} bytes, sha256={digest})')


if __name__ == '__main__':
    main()
