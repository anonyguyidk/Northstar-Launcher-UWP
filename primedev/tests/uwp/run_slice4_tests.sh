#!/usr/bin/env bash
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
out="${TMPDIR:-/tmp}/northstar_slice4_tests"

# Compile the test against actual production headers AND implementation
g++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic \
  -I"$repo_root/primedev" \
  "$repo_root/primedev/tests/uwp/slice4_tests.cpp" \
  "$repo_root/primedev/core/telemetry_logger.cpp" \
  "$repo_root/primedev/core/memoryguard.cpp" \
  -o "$out"

echo "Running Slice 4 tests..."
"$out"
