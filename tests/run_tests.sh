#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CXX="${CXX:-g++}"
CXXFLAGS=(-std=c++23 -O2 -Wall -Wextra -Werror)

SANITIZE=0
for arg in "$@"; do
    case "$arg" in
        --sanitize)
            SANITIZE=1
            ;;
        *)
            echo "Unknown option: $arg" >&2
            echo "Usage: $0 [--sanitize]" >&2
            exit 2
            ;;
    esac
done

if [[ "$SANITIZE" -eq 1 ]]; then
    CXXFLAGS=(-std=c++23 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer)
fi

BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/scrolloverview-tests.XXXXXX")"
trap 'rm -rf "$BUILD_DIR"' EXIT

echo "Building tests with $CXX (sanitize=$SANITIZE)..."

"$CXX" "${CXXFLAGS[@]}" "$SCRIPT_DIR/test_floors.cpp" -o "$BUILD_DIR/test_floors"
"$CXX" "${CXXFLAGS[@]}" "$SCRIPT_DIR/test_labels_cache.cpp" -o "$BUILD_DIR/test_labels_cache"

echo ""
"$BUILD_DIR/test_floors"
"$BUILD_DIR/test_labels_cache"
