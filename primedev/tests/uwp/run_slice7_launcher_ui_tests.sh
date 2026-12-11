#!/usr/bin/env bash
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
out="${TMPDIR:-/tmp}/northstar_slice7_launcher_ui_tests"

g++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic \
  -I"$repo_root/primedev" \
  "$repo_root/primedev/tests/uwp/slice7_launcher_ui_tests.cpp" \
  -o "$out"

echo "Running Slice 7 launcher UI tests..."
"$out"
