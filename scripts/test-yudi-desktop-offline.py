#!/usr/bin/env python3
"""Run the host-side display, crash-export and dual-system regression suites."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))

MODULES = [
    'test-yudi-display-startup',
    'test-yudi-crash-selection',
    'test-yudi-log',
    'test-yudi-preflight',
    'test-dual-system-config',
]


def main():
    loader = unittest.TestLoader()
    suite = unittest.TestSuite()
    for module in MODULES:
        suite.addTests(loader.loadTestsFromName(module))
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == '__main__':
    raise SystemExit(main())
