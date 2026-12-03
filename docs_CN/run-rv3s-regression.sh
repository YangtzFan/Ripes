#!/usr/bin/env bash
# Usage: bash docs_CN/run-rv3s-regression.sh [build-directory]
set -euo pipefail
root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="${1:-$root/build-linux-rebuild}"
if [[ "$build" != /* ]]; then
    build="$PWD/$build"
fi
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"
cmake -S "$root" -B "$build" -DRIPES_BUILD_TESTS=ON
cmake --build "$build" --target tst_rv3s --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-2}"
# Use the executable directly: this repository does not enable CTest discovery.
"$build/test/tst_rv3s"
