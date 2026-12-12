#!/usr/bin/env bash
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
out="${TMPDIR:-/tmp}/northstar_slice10_runtime_tests"
g++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic \
  -I"$repo_root/primedev" \
  "$repo_root/primedev/tests/uwp/slice10_runtime_tests.cpp" \
  -o "$out"
echo "Running Slice 10 runtime safeguards tests..."
"$out"
