#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../../.." && pwd)"
BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/northstar-steam-transport-tests-XXXXXX")"
BINARY="$BUILD_DIR/steam_transport_tests"

mkdir -p -- "$BUILD_DIR"

CORE="$REPO_ROOT/primedev/core"

g++ -std=c++20 -Wall -Wextra -Werror -pedantic \
    -I"$REPO_ROOT/primedev" \
    "$SCRIPT_DIR/steam_transport_tests.cpp" \
    "$CORE/steam_crypto.cpp" \
    "$CORE/steam_rsa.cpp" \
    "$CORE/steam_protobuf.cpp" \
    "$CORE/steam_deflate.cpp" \
    "$CORE/steam_lzma.cpp" \
    "$CORE/steam_zip.cpp" \
    "$CORE/steam_zstd.cpp" \
    "$CORE/steam_socket.cpp" \
    "$CORE/steam_pics_parser.cpp" \
    "$CORE/steam_cm_client.cpp" \
    "$CORE/steam_manifest_parser.cpp" \
    "$CORE/steam_chunk_transform.cpp" \
    "$CORE/steam_cdn_client.cpp" \
    "$CORE/steam_http_curl.cpp" \
    "$CORE/steam_depot_transport.cpp" \
    -o "$BINARY"

"$BINARY"

printf 'Test binary: %s\n' "$BINARY"
