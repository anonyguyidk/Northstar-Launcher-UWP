#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../../.." && pwd)"
BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/northstar-slice5b-depot-tests-XXXXXX")"
BINARY="$BUILD_DIR/slice5b_depot_tests"

mkdir -p -- "$BUILD_DIR"

g++ -std=c++20 -Wall -Wextra -Werror -pedantic \
    -I"$REPO_ROOT/primedev" \
    "$SCRIPT_DIR/slice5b_depot_tests.cpp" \
    "$REPO_ROOT/primedev/core/uwp_depot_downloader.cpp" \
    -o "$BINARY"

"$BINARY"

printf 'Test binary: %s\n' "$BINARY"
