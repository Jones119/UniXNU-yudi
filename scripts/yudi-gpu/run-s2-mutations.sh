#!/bin/bash
# Explicit mutation entry point for the S2 BO/ring/adapter/CP lifecycle guards.
# Kept separate from run-exec-tests.sh so the default host suite keeps its
# runtime; run this when changing an S2 boundary or its tests.
# Never touches a device.
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)

export CC=${CC:-clang}
exec python3 "$HERE/mutate-s2-lifecycle.py"
