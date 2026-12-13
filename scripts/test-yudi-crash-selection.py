#!/usr/bin/env python3
"""Host tests for fallback selection after an unchanged crash report."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'scripts/YudiCrashSelection.h'
SOURCE = ROOT / 'scripts/YudiCrashLog.cpp'

HARNESS = r'''
#include <assert.h>
#include <string.h>
#include "YudiCrashSelection.h"

int main(void) {
    using yudi_crash::find_json_key;
    using yudi_crash::find_triggered_thread;
    using yudi_crash::select_report;
    using yudi_crash::unchanged_report;
    assert(!unchanged_report("/a.ips", 10, "/a.ips", 11));
    assert(!unchanged_report("/a.ips", 10, "/b.ips", 10));
    assert(!unchanged_report("/a.ips", 10, "", 0));
    assert(unchanged_report("/a.ips", 10, "/a.ips", 10));
    const char *primary = "SpringBoard-old.ips";
    const char *target = "iconservicesagent-new.ips";
    const char *other = "watchdogd-new.ips";

    assert(strcmp(select_report(primary, target, other, 0), primary) == 0);
    assert(strcmp(select_report(primary, target, other, 1), target) == 0);
    assert(strcmp(select_report(primary, target, other, 2), other) == 0);
    assert(select_report(primary, target, other, 3) == nullptr);

    // Absent and duplicate candidates must not consume a selection step.
    assert(strcmp(select_report(primary, "", other, 1), other) == 0);
    assert(strcmp(select_report(primary, primary, other, 1), other) == 0);
    assert(strcmp(select_report("", target, other, 0), target) == 0);
    assert(strcmp(select_report("", target, other, 1), other) == 0);
    assert(strcmp(select_report("", "", other, 0), other) == 0);
    assert(select_report("", "", "", 0) == nullptr);
    assert(select_report(nullptr, nullptr, nullptr, 0) == nullptr);

    const char json[] = "{\"threads\":[{\"triggered\":false},"
        "{\"triggered\" : true,\"id\":7,\"threadState\":{\"x\":["
        "{\"value\":0},{\"value\":2929}],\"lr\":{\"value\":7325149892},"
        "\"esr\":{\"value\":2181038085},\"pc\":{\"value\":0}},"
        "\"queue\":\"iconservicesagent workloop\",\"frames\":[]}],"
        "\"usedImages\":[{\"name\":\"CoreImage\"}]}";
    const uint64_t json_len = sizeof(json) - 1;
    const uint64_t triggered = find_triggered_thread(json, json_len);
    assert(triggered != UINT64_MAX);
    assert(strncmp(json + triggered, "\"triggered\"", 11) == 0);
    assert(find_triggered_thread(json, triggered) == UINT64_MAX);
    assert(find_json_key(json, json_len, "\"usedImages\"") > triggered);
    const char spaced[] = "{\"threads\":[{\"triggered\":true}]}";
    assert(find_triggered_thread(spaced, sizeof(spaced) - 1) != UINT64_MAX);
    assert(find_triggered_thread("{}", 2) == UINT64_MAX);
    assert(find_triggered_thread(nullptr, 0) == UINT64_MAX);
    return 0;
}
'''


class CrashSelectionTests(unittest.TestCase):
    def test_fallback_policy_compiles_and_selects_only_after_duplicate_primary(self):
        self.assertTrue(HEADER.is_file(), 'missing host-testable crash selector')
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'test.cpp'
            binary = Path(directory) / 'test'
            source.write_text(HARNESS)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(HEADER.parent), str(source), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_exporter_advances_through_target_and_triggered_thread(self):
        text = SOURCE.read_text()
        self.assertIn('YudiCrashSelection.h', text)
        self.assertIn('select_report(\n\t\t\t    picks.preferred, picks.target, picks.any, stage)', text)
        self.assertIn('const char target_prefix[] = "iconservicesagent"', text)
        self.assertIn('find_triggered_thread(data, length)', text)
        self.assertIn('exportedTargetPath', text)
        self.assertIn('exportedAnyPath', text)
        self.assertIn('triggered thread', text)

    def test_aliases_update_every_matching_export_state(self):
        text = SOURCE.read_text()
        update = text.split('// Remember all categories', 1)[-1]
        self.assertIn('if (strcmp(selected, picks.preferred) == 0)', update)
        self.assertIn('if (strcmp(selected, picks.target) == 0)', update)
        self.assertIn('if (strcmp(selected, picks.any) == 0)', update)
        self.assertNotIn('} else if (isTarget) {', update)

    def test_display_thread_takes_start_and_end_registry_snapshots(self):
        display = (ROOT / 'scripts/YudiDisplayProbe.cpp').read_text()
        self.assertIn('extern "C" void yudi_graphics_registry_snapshot(const char *phase);', display)
        thread = display[display.index('static void yudi_crash_thread'):]
        thread = thread[:thread.index('\n}')]
        self.assertIn('yudi_graphics_registry_snapshot("early");', thread)
        self.assertLess(thread.index('yudi_graphics_registry_snapshot("early");'),
                        thread.index('IOSleep((uint32_t)delay * 1000);'))
        self.assertIn('yudi_graphics_registry_snapshot("start");', thread)
        self.assertIn('yudi_graphics_registry_snapshot("end");', thread)

    def test_registry_filter_is_specific_and_bounded(self):
        source = SOURCE.read_text()
        self.assertIn('YudiGraphicsRegistry.h', source)
        harness = r'''
#include <assert.h>
#include <string.h>
#include "YudiGraphicsRegistry.h"
int main(void) {
    using yudi_graphics::is_interesting_name;
    assert(is_interesting_name("AGXAccelerator"));
    assert(is_interesting_name("IOGPUDevice"));
    assert(is_interesting_name("IOAcceleratorES"));
    assert(is_interesting_name("AppleMetalDisplayController"));
    assert(is_interesting_name("EAGLContext"));
    assert(is_interesting_name("OpenGLESContext"));
    assert(!is_interesting_name("IOMobileFramebuffer"));
    assert(!is_interesting_name("IOSurfaceRoot"));
    assert(is_interesting_name("gpu-clock"));
    assert(!is_interesting_name("clock-controller"));
    assert(!is_interesting_name(""));
    assert(!is_interesting_name(nullptr));
    assert(yudi_graphics::same_category("IOGPUDevice", "IOGPUDevice"));
    assert(!yudi_graphics::same_category("AGXAccelerator", "IOGPUDevice"));
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as directory:
            source_path = Path(directory) / 'test.cpp'
            binary = Path(directory) / 'test'
            source_path.write_text(harness)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                             '-I', str(HEADER.parent), str(source_path), '-o', str(binary)],
                            check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main(verbosity=2)
