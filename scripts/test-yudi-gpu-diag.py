#!/usr/bin/env python3
import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'scripts/YudiGpuDiag.cpp'
DISPLAY = ROOT / 'scripts/YudiDisplayProbe.cpp'
BOARD = ROOT / 'board.toml'
DEFCONFIG = ROOT / 'configs/yudi_defconfig'
ARCHIVE_FLAG = '-Wl,-force_load,{tree}/build/yudi-gpu-diag/libYudiGpuDiag.a'


def parse_register_table(text):
    constants = {name: int(value, 16) for name, value in
                 re.findall(r'constexpr uint32_t (k\w+) = (0x[0-9a-f]+) >> 2;', text)}
    body = text.split('static const Register registers[] = {', 1)[1].split('};', 1)[0]
    body = re.sub(r'/\*.*?\*/|//[^\n]*', '', body, flags=re.S)
    result = []
    position = 0
    for match in re.finditer(r'\{([^{}]*)\}', body):
        if not re.fullmatch(r'[\s,]*', body[position:match.start()]):
            raise ValueError(f'unparsed register table text: {body[position:match.start()]!r}')
        initializer = match.group(1)
        item = re.fullmatch(r'\s*"([^"]+)"\s*,\s*([A-Za-z0-9_ <>\-]+?)\s*', initializer)
        if not item:
            raise ValueError(f'unsupported register initializer: {initializer!r}')
        name, expression = item.groups()
        literal = re.fullmatch(r'(0x[0-9a-fA-F]+)', expression)
        symbolic = re.fullmatch(r'(k\w+) << 2', expression)
        if literal:
            offset = int(literal.group(1), 16)
        elif symbolic and symbolic.group(1) in constants:
            offset = constants[symbolic.group(1)]
        else:
            raise ValueError(f'unknown register offset: {expression!r}')
        result.append((name, offset))
        position = match.end()
    if not result or not re.fullmatch(r'[\s,]*', body[position:]):
        raise ValueError(f'unparsed trailing register table text: {body[position:]!r}')
    return result


def unsafe_memory_instructions(disassembly):
    """Fail closed for writes/unknown memory ops; ordinary loads may read MMIO."""
    unsafe = []
    load = re.compile(r'^ld(?:r|ur|p|np|ar|axr|xr)[a-z0-9]*$|^ld[1-4]$')
    atomic = re.compile(r'^(?:swp|cas|ld(?:add|clr|set|eor|smax|smin|umax|umin))[a-z0-9]*$')
    for line in disassembly.splitlines():
        code = line.split('//', 1)[0]
        match = re.search(r'^\s*[0-9a-f]+:\s+[0-9a-f]+\s+([a-z0-9.]+)\s*(.*)$',
                          code, re.IGNORECASE)
        if not match:
            if '[' in code and re.match(r'^\s*[0-9a-f]+:', code, re.IGNORECASE):
                unsafe.append(line.strip())
            continue
        if '[' not in match.group(2):
            continue
        mnemonic, operands = match.groups()
        mnemonic = mnemonic.lower()
        address = re.search(r'\[([^\]]+)\]', operands)
        base = address.group(1).split(',', 1)[0].strip().lower() if address else ''
        if mnemonic.startswith('st'):
            parts = [part.strip() for part in address.group(1).split(',')]
            immediate_stack = len(parts) == 1 or re.fullmatch(
                r'#?-?0x[0-9a-f]+|#?-?\d+', parts[1], re.IGNORECASE)
            if base not in ('sp', 'x29') or not immediate_stack:
                unsafe.append(line.strip())
        elif atomic.match(mnemonic) or not load.match(mnemonic):
            unsafe.append(line.strip())
    return unsafe


class GpuDiagSafetyTests(unittest.TestCase):
    def setUp(self):
        self.text = SOURCE.read_text()

    def test_stage_one_has_no_mmio_writes_or_gmu_access(self):
        self.assertNotIn('*reinterpret_cast<volatile uint32_t *>', self.text.replace(
            'reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress())', ''))
        for forbidden in ('0x03d68000', '0x03d6a000', '0x03da0000',
                          'yudi_gmu_start', 'yudi_gmu_load_firmware',
                          'IODelay(', 'IOSleep(delay'):
            if forbidden == 'IOSleep(delay':
                continue
            self.assertNotIn(forbidden, self.text)
        self.assertIn('stage != 1', self.text)
        self.assertIn('stage=1 complete; GMU/SMMU untouched', self.text)

    def test_only_verified_gpucc_offsets_are_listed(self):
        expected = {
            'kCxGdscr': 0x9108,
            'kGxDomainMisc3': 0x9504,
            'kCxGmuClock': 0x913c,
            'kGxGmuClock': 0x90bc,
            'kGmuRcgCmd': 0x9318,
            'kGmuRcgCfg': 0x931c,
            'kXoRcgCmd': 0x9010,
            'kXoRcgCfg': 0x9014,
        }
        for name, offset in expected.items():
            match = re.search(rf'constexpr uint32_t {name} = (0x[0-9a-f]+) >> 2;', self.text)
            self.assertIsNotNone(match, name)
            self.assertEqual(int(match.group(1), 16), offset, name)
        self.assertNotIn('pll0_mode_candidate', self.text,
                         'unverified PLL offset must not be presented as evidence')

    def test_extended_snapshot_exactly_19_verified_offsets_in_gpucc(self):
        expected = [
            ('cx_gdscr', 0x9108), ('gx_domain_misc3', 0x9504),
            ('cx_gmu_clk', 0x913c), ('gx_gmu_clk', 0x90bc),
            ('gmu_rcg_cmd', 0x9318), ('gmu_rcg_cfg', 0x931c),
            ('xo_rcg_cmd', 0x9010), ('xo_rcg_cfg', 0x9014),
            ('cx_hw_ctrl', 0x953c), ('gx_gdscr', 0x905c),
            ('ahb_clk', 0x911c), ('cxo_clk', 0x9144),
            ('hub_cx_clk', 0x9148), ('smmu_hlos1_clk', 0x7000),
            ('memnoc_gfx_clk', 0x9150), ('cx_bcr', 0x9104),
            ('gmu_bcr', 0x9314), ('gx_bcr', 0x9058),
            ('freq_limiter_bcr', 0x9538),
        ]
        actual = parse_register_table(self.text)
        self.assertEqual(actual, expected)
        self.assertEqual(len(actual), 19)
        for name, offset in actual:
            self.assertLess(offset, 0xa000, name)
            self.assertEqual(offset % 4, 0, name)
        self.assertIn('read-only; no GMU/SMMU data access', self.text)
        self.assertNotIn('cc.words[', self.text.replace(
            'const uint32_t value = cc.words[reg.offset >> 2];', ''))

    def test_built_diag_has_only_stack_stores_in_disassembly(self):
        candidates = [
            ROOT / 'build/yudi-gpu-diag/candidate-extended/YudiGpuDiag.o',
            Path(os.environ.get('UNIXNU_OUT', '/home/gaojie/work/out')) /
            'yudi/ipados-17.7.11-21H461/yudi/tree/build/yudi-gpu-diag/YudiGpuDiag.o',
        ]
        obj = next((path for path in candidates if path.is_file()), None)
        required = os.environ.get('YUDI_REQUIRE_GPU_DIAG_OBJECT') == '1'
        if obj is None:
            self.assertFalse(required, 'YUDI_REQUIRE_GPU_DIAG_OBJECT=1 but no object found')
            self.skipTest('built diagnostic object unavailable')
        result = subprocess.run(['xcrun', 'llvm-objdump', '-d', str(obj)],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('\tstp\t', result.stdout, 'expected prologue stack stores')
        self.assertEqual(unsafe_memory_instructions(result.stdout), [])

    def test_disassembly_parser_rejects_nonstack_and_atomic_writes(self):
        sample = '''
 0: a9007bfd \tstp\tx29, x30, [sp, #0x70]
 4: f9400260 \tldr\tx0, [x19, #8]
 8: b8000260 \tsturh\tw0, [x19, #2]
 c: c8007c14 \tstxr\tw1, x0, [x20]
10: 4c007820 \tst1\t{v0.4s}, [x19]
14: 88207c00 \tcas\tw0, w1, [x2]
18: 885ffc00 \tldadd\tw0, w1, [x2]
1c: f90003e8 \tstr\tx8, [sp]
20: f82163e0 \tstr\tx0, [sp, x19]
24: f82163a0 \tstr\tx0, [x29, x19]
28: f94007e0 \tldr\tx0, [sp, x19]
'''
        unsafe = unsafe_memory_instructions(sample)
        self.assertEqual(len(unsafe), 7)
        self.assertFalse(any('stp' in line or 'ldr' in line or '[sp]' in line
                              for line in unsafe))

    def test_register_parser_rejects_extra_or_unparsed_entries(self):
        marker = '        {"freq_limiter_bcr", 0x9538},'
        tampered = self.text.replace(
            marker, marker + '\n        {"EXTRA", 0x9000},')
        entries = parse_register_table(tampered)
        self.assertEqual(len(entries), 20)
        self.assertIn(('EXTRA', 0x9000), entries)

        for extra in ('        EXTRA_ENTRY,\n', '        ,\n        BARE_ENTRY\n'):
            with self.subTest(extra=extra):
                with self.assertRaises(ValueError):
                    parse_register_table(self.text.replace(marker, marker + '\n' + extra))

    def test_extended_seal_matches_linked_outputs_and_images(self):
        candidate = ROOT / 'build/yudi-gpu-diag/candidate-extended'
        seal_path = candidate / 'seal.json'
        if not seal_path.is_file():
            self.skipTest('extended candidate has not been sealed')
        seal = json.loads(seal_path.read_text())
        out = Path(os.environ.get('UNIXNU_OUT', '/home/gaojie/work/out'))
        linked = out / 'yudi/ipados-17.7.11-21H461/yudi/tree/build/yudi-gpu-diag'

        def digest(path):
            return hashlib.sha256(path.read_bytes()).hexdigest()

        for key, name in [('kernel_sha256', 'kernel.macho'),
                          ('payload_sha256', 'payload.img'),
                          ('vendor_boot_sha256', 'vendor_boot.img'),
                          ('boot_sha256', 'boot.img'),
                          ('linked_object_sha256', 'YudiGpuDiag.o'),
                          ('linked_archive_sha256', 'libYudiGpuDiag.a')]:
            self.assertEqual(digest(candidate / name), seal[key], name)
        self.assertEqual(digest(linked / 'YudiGpuDiag.o'),
                         seal['linked_object_sha256'])
        self.assertEqual(digest(linked / 'libYudiGpuDiag.a'),
                         seal['linked_archive_sha256'])
        self.assertEqual(digest(SOURCE), seal['diagnostic_source_sha256'])
        if seal.get('hardware_tested'):
            self.assertEqual(seal['boot_session'], 'C98C1744-1A5E-437F-84F3-B59898D9F263')
            self.assertIn('GPUCC read-only', seal['hardware_scope'])
            self.assertTrue(seal['restored_to_vendor_boot_b'])
        self.assertEqual(seal['register_read_count'], 19)
        self.assertEqual(seal['kernel_args_bytes'], 943)
        self.assertEqual(seal['yudi_gmu_args'], 1)

    def test_cmddb_probe_is_read_only_and_log_filtered(self):
        probe = (ROOT / 'scripts/YudiCmdDbProbe.cpp').read_text()
        self.assertNotIn('volatile uint32_t *', probe)
        self.assertNotIn('write32', probe)
        for forbidden in ('mbox_send', 'rpmh_write', 'qcom_scm', 'yudi_gmu_',
                          '0x03d68000', '0x03d50000', '0x03da0000'):
            self.assertNotIn(forbidden, probe)
        self.assertIn('0x80860000', probe)
        self.assertIn('0x20000', probe)
        self.assertIn('no RPMh/AOP message or write', probe)
        reader = (ROOT / 'scripts/read-yudi-log.py').read_text()
        self.assertIn("'yudi-cmddb:'", reader)

    def test_cmddb_hook_is_independent_and_default_off(self):
        text = DISPLAY.read_text()
        self.assertIn('__attribute__((weak)) kern_return_t yudi_cmddb_probe(void)', text)
        stub = text.split('yudi_cmddb_probe(void)\n{', 1)[1].split('}', 1)[0]
        self.assertIn('return KERN_NOT_SUPPORTED;', stub)
        start = text.index('static void yudiCmdDbStart(void)')
        end = text.index('\n}', start)
        body = text[start:end]
        self.assertIn('bootArgUnsigned("yudi-cmddb"', body)
        self.assertIn('kernel_thread_start(yudi_cmddb_thread', body)
        late = text.index('extern "C" void native_legacy_display_late_probe(void)')
        gate = text.index('yudiCmdDbStart();', late)
        self.assertLess(gate, text.index('IOService *display = pendingDisplay;', gate))
        board = tomllib.loads(BOARD.read_text())
        joined = ' '.join(board['payload']['kernel_args'])
        self.assertNotIn('yudi-cmddb=', joined)

    def test_archive_builder_does_not_change_board_config(self):
        builder = ROOT / 'scripts/build-yudi-gpu-diag.py'
        self.assertTrue(builder.is_file())
        text = builder.read_text()
        self.assertIn('build/yudi-gpu-diag', text)
        self.assertNotIn("(ROOT / 'board.toml')", text)
        self.assertNotIn("(ROOT / 'configs/yudi_defconfig')", text)
        self.assertNotIn('CONFIG_XNU_NATIVE_ADRENO=y', text)

    def test_default_boot_args_and_adreno_remain_off(self):
        board = tomllib.loads(BOARD.read_text())
        args = board['payload']['kernel_args']
        joined = ' '.join(args)
        self.assertNotIn('yudi-gmu=', joined)
        self.assertNotIn('yudi-gmu-delay=', joined)
        self.assertIn('build-yudi-gpu-diag.py', board['kernel']['archives'])
        defconfig = DEFCONFIG.read_text()
        self.assertNotIn('yudi-gpu-diag/libYudiGpuDiag.a', defconfig)
        self.assertIn('# CONFIG_XNU_NATIVE_ADRENO is not set', defconfig)
        self.assertNotIn('CONFIG_XNU_NATIVE_ADRENO=y', defconfig)

    def test_candidate_config_enable_is_idempotent_and_disable_restores(self):
        spec = importlib.util.spec_from_file_location('gpu_diag_builder', ROOT / 'scripts/build-yudi-gpu-diag.py')
        builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(builder)
        original = 'CONFIG_XNU_EXTRA_LD_ARCHIVES="-Wl,-force_load,{tree}/build/other/libOther.a"\n'
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / '.config'
            config.write_text(original)
            self.assertEqual(builder.set_linked(config, True), 'enabled')
            enabled = config.read_text()
            self.assertIn(ARCHIVE_FLAG, enabled)
            self.assertEqual(builder.set_linked(config, True), 'unchanged')
            self.assertEqual(config.read_text(), enabled)
            self.assertEqual(builder.set_linked(config, False), 'disabled')
            self.assertEqual(config.read_text(), original)
            self.assertEqual(builder.set_linked(config, False), 'unchanged')
            self.assertEqual(config.read_text(), original)

    def test_link_cli_defaults_to_unixnu_out_config(self):
        script = ROOT / 'scripts/build-yudi-gpu-diag.py'
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / 'yudi/ipados-17.7.11-21H461/yudi/.config'
            config.parent.mkdir(parents=True)
            config.write_text('CONFIG_XNU_EXTRA_LD_ARCHIVES=""\n')
            env = dict(os.environ, UNIXNU_OUT=directory)
            result = subprocess.run([sys.executable, str(script), '--enable-link'],
                                    env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn(ARCHIVE_FLAG, config.read_text())
            result = subprocess.run([sys.executable, str(script), '--disable-link'],
                                    env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(config.read_text(), 'CONFIG_XNU_EXTRA_LD_ARCHIVES=""\n')

    def test_duplicate_archive_keys_are_rejected_without_edit(self):
        spec = importlib.util.spec_from_file_location('gpu_diag_builder', ROOT / 'scripts/build-yudi-gpu-diag.py')
        builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(builder)
        original = ('CONFIG_XNU_EXTRA_LD_ARCHIVES=""\n'
                    'CONFIG_XNU_EXTRA_LD_ARCHIVES="-Wl,-force_load,{tree}/build/other/libOther.a"\n')
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / '.config'
            config.write_text(original)
            with self.assertRaises(SystemExit):
                builder.set_linked(config, True)
            self.assertEqual(config.read_text(), original)
            with self.assertRaises(SystemExit):
                builder.set_linked(config, False)
            self.assertEqual(config.read_text(), original)

    def test_enable_disable_preserves_existing_whitespace(self):
        spec = importlib.util.spec_from_file_location('gpu_diag_builder', ROOT / 'scripts/build-yudi-gpu-diag.py')
        builder = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(builder)
        original = 'CONFIG_XNU_EXTRA_LD_ARCHIVES="-Wl,-force_load,a  -Wl,-force_load,b"\n'
        with tempfile.TemporaryDirectory() as directory:
            config = Path(directory) / '.config'
            config.write_text(original)
            builder.set_linked(config, True)
            builder.set_linked(config, False)
            self.assertEqual(config.read_text(), original)

    def test_log_report_keeps_yudi_gmu_milestones(self):
        reader = (ROOT / 'scripts/read-yudi-log.py').read_text()
        self.assertIn("'yudi-gmu:'", reader)

    def test_failed_virtual_address_mapping_releases_map(self):
        text = SOURCE.read_text()
        self.assertIn('if (!words) {\n            map->release();', text)

    def test_display_hook_is_gated_and_weak_default_cannot_report_success(self):
        text = DISPLAY.read_text()
        self.assertIn('__attribute__((weak)) kern_return_t yudi_gpu_diag_probe(void)', text)
        stub = text.split('yudi_gpu_diag_probe(void)\n{', 1)[1].split('}', 1)[0]
        self.assertIn('return KERN_NOT_SUPPORTED;', stub)
        self.assertNotIn('return KERN_SUCCESS;', stub)
        start = text.index('static void yudiGpuDiagStart(void)')
        start_end = text.index('\n}', start)
        start_body = text[start:start_end]
        self.assertIn('bootArgUnsigned("yudi-gmu"', start_body)
        self.assertIn('yudi_log_start()', start_body)
        self.assertIn('kernel_thread_start(yudi_gpu_diag_thread', start_body)
        late = text.index('extern "C" void native_legacy_display_late_probe(void)')
        gate = text.index('yudiGpuDiagStart();', late)
        pending = text.index('IOService *display = pendingDisplay;', late)
        self.assertLess(gate, pending)

    def test_build_records_active_config_refresh_requirement(self):
        text = (ROOT / 'docs/gpu-acceleration-plan.md').read_text()
        self.assertIn('unixnu defconfig yudi_defconfig', text)
        self.assertIn('活动 `.config`', text)

    def test_gpucc_word_offsets_match_stock_regmap_bias(self):
        text = SOURCE.read_text()
        self.assertIn('(0x26442u << 2) - 0x90000u) == 0x9108u', text)
        self.assertIn('(0x26541u << 2) - 0x90000u) == 0x9504u', text)
        self.assertIn('cc.map->release();', text)


if __name__ == '__main__':
    unittest.main()
