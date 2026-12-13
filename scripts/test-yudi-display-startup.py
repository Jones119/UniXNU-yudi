#!/usr/bin/env python3
"""Host tests for bounded display waits and one-shot diagnostic startup."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'scripts/YudiDisplayStartup.h'
DISPLAY = ROOT / 'scripts/YudiDisplayProbe.cpp'

HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <vector>
#include "YudiDisplayStartup.h"

struct FakeService {
    int value;
};

int main(void) {
    using yudi_display::clamp_surface_wait_ms;
    using yudi_display::surface_wait_slices;
    using yudi_display::wait_for_surface;
    using yudi_display::start_once;

    assert(clamp_surface_wait_ms(0) == 15000);
    assert(clamp_surface_wait_ms(1) == 1);
    assert(clamp_surface_wait_ms(15000) == 15000);
    assert(clamp_surface_wait_ms(60001) == 60000);
    assert(surface_wait_slices(15000, 1000) == 15);
    assert(surface_wait_slices(15500, 1000) == 16);

    std::vector<uint64_t> timeouts;
    int calls = 0;
    FakeService service{7};
    auto wait = [&](uint64_t timeout_ns) -> FakeService * {
        timeouts.push_back(timeout_ns);
        return ++calls == 3 ? &service : nullptr;
    };
    FakeService *found = wait_for_surface(wait, 15000, 1000000000ULL);
    assert(found == &service);
    assert(calls == 3);
    assert(timeouts.size() == 3);
    for (uint64_t timeout : timeouts) assert(timeout == 1000000000ULL);

    calls = 0;
    auto never = [&](uint64_t timeout_ns) -> FakeService * {
        ++calls;
        timeouts.push_back(timeout_ns);
        return nullptr;
    };
    assert(wait_for_surface(never, 4000, 1000000000ULL) == nullptr);
    assert(calls == 4);

    timeouts.clear();
    assert(wait_for_surface(never, 4500, 1000000000ULL) == nullptr);
    assert(timeouts.size() == 5);
    assert(timeouts[0] == 1000000000ULL);
    assert(timeouts[1] == 1000000000ULL);
    assert(timeouts[2] == 1000000000ULL);
    assert(timeouts[3] == 1000000000ULL);
    assert(timeouts[4] == 500000000ULL);

    calls = 0;
    assert(wait_for_surface(wait, 0, 1000000000ULL) == nullptr);
    assert(calls == 0);

    volatile unsigned state = 0;
    int starts = 0;
    assert(start_once(state, [&]() -> bool { ++starts; return true; }));
    assert(state == 1 && starts == 1);
    assert(!start_once(state, [&]() -> bool { ++starts; return true; }));
    assert(starts == 1);

    state = 0;
    assert(!start_once(state, [&]() -> bool { ++starts; return false; }));
    assert(state == 0);
    assert(start_once(state, [&]() -> bool { ++starts; return true; }));
    assert(state == 1 && starts == 3);

    puts("PASS display startup policies");
    return 0;
}
'''


class DisplayStartupTests(unittest.TestCase):
    def test_policy_helpers_compile_and_enforce_bounds(self):
        self.assertTrue(HEADER.is_file(), 'missing host-testable startup policy header')
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'test.cpp'
            binary = Path(directory) / 'test'
            source.write_text(HARNESS)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                            '-I', str(HEADER.parent), str(source), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn('PASS display startup policies', result.stdout)

    def test_late_probe_uses_bounded_wait_and_starts_crash_before_display_gate(self):
        text = DISPLAY.read_text()
        late = text[text.index('extern "C" void native_legacy_display_late_probe(void)'):]
        self.assertIn('yudiCrashLogStart();', late)
        self.assertLess(late.index('yudiCrashLogStart();'), late.index('IOService *display = pendingDisplay;'))
        self.assertIn('yudi-surface-wait-ms', late)
        self.assertIn('wait_for_surface(', late)
        self.assertNotIn('waitForMatchingService(matching, 5000000000ULL)', late)
        started = text[text.index('static void yudiCrashLogStart(void)'):]
        started = started[:started.index('\n}')]
        self.assertIn('start_once(', started)
        self.assertIn('yudi_log_start();', started)
        old_block = 'bootArgUnsigned("yudi-crash-log", &crash)'
        self.assertEqual(text.count(old_block), 0)

    def test_display_archive_tracks_startup_header(self):
        builder = (ROOT / 'scripts/build-gop-legacy-display.py').read_text()
        self.assertIn("'-I', ROOT / 'scripts'", builder)
        self.assertIn("'scripts/YudiDisplayStartup.h'", builder)


if __name__ == '__main__':
    unittest.main(verbosity=2)
