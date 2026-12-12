#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd -- "$SCRIPT_DIR/../../.." && pwd)"
BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/northstar-steam-transport-tests-XXXXXX")"
BINARY="$BUILD_DIR/steam_transport_tests"

mkdir -p -- "$BUILD_DIR"

g++ -std=c++20 -Wall -Wextra -Werror -pedantic \
    -I"$REPO_ROOT/primedev" \
    -I"$REPO_ROOT/primedev/core" \
    -fsanitize=address -fno-omit-frame-pointer \
    "$SCRIPT_DIR/steam_transport_tests.cpp" \
    "$REPO_ROOT/primedev/core/steam_crypto.cpp" \
    "$REPO_ROOT/primedev/core/steam_rsa.cpp" \
    "$REPO_ROOT/primedev/core/steam_protobuf.cpp" \
    "$REPO_ROOT/primedev/core/steam_deflate.cpp" \
    "$REPO_ROOT/primedev/core/steam_lzma.cpp" \
    "$REPO_ROOT/primedev/core/steam_zip.cpp" \
    "$REPO_ROOT/primedev/core/steam_zstd.cpp" \
    "$REPO_ROOT/primedev/core/steam_socket.cpp" \
    "$REPO_ROOT/primedev/core/steam_pics_parser.cpp" \
    "$REPO_ROOT/primedev/core/steam_cm_client.cpp" \
    "$REPO_ROOT/primedev/core/steam_manifest_parser.cpp" \
    "$REPO_ROOT/primedev/core/steam_chunk_transform.cpp" \
    "$REPO_ROOT/primedev/core/steam_cdn_client.cpp" \
    "$REPO_ROOT/primedev/core/steam_http_curl.cpp" \
    "$REPO_ROOT/primedev/core/steam_depot_transport.cpp" "$REPO_ROOT/primedev/core/uwp_depot_downloader.cpp" \
    -o "$BINARY" -lz /usr/lib/x86_64-linux-gnu/libssl.so.3 /usr/lib/x86_64-linux-gnu/libcrypto.so.3

"$BINARY"

printf 'Test binary: %s\n' "$BINARY"
