#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CXX="${CXX:-g++}"
MODE="default"

for arg in "$@"; do
    case "$arg" in
        --sanitize)
            if [[ "$MODE" != "default" ]]; then
                echo "Options --sanitize and --tsan are mutually exclusive" >&2
                exit 2
            fi
            MODE="sanitize"
            ;;
        --tsan)
            if [[ "$MODE" != "default" ]]; then
                echo "Options --sanitize and --tsan are mutually exclusive" >&2
                exit 2
            fi
            MODE="tsan"
            ;;
        *)
            echo "Unknown option: $arg" >&2
            echo "Usage: $0 [--sanitize | --tsan]" >&2
            exit 2
            ;;
    esac
done

case "$MODE" in
    default)
        CXXFLAGS=(-std=c++23 -O2 -Wall -Wextra -Werror -pthread)
        ;;
    sanitize)
        CXXFLAGS=(-std=c++23 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -pthread)
        ;;
    tsan)
        CXXFLAGS=(-std=c++23 -O1 -g -Wall -Wextra -Werror -fsanitize=thread -fno-omit-frame-pointer -pthread)
        export TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}"
        ;;
esac

if ! command -v pkg-config >/dev/null 2>&1; then
    echo "Error: pkg-config is required to locate lua5.4/lua for test_config_lua.cpp" >&2
    exit 1
fi

LUA_PKG=""
if pkg-config --exists lua5.4; then
    LUA_PKG="lua5.4"
elif pkg-config --exists lua; then
    LUA_PKG="lua"
else
    echo "Error: neither lua5.4 nor lua was found via pkg-config" >&2
    exit 1
fi

read -r -a LUA_CFLAGS <<< "$(pkg-config --cflags "$LUA_PKG")"
read -r -a LUA_LIBS <<< "$(pkg-config --libs "$LUA_PKG")"

BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/scrolloverview-tests.XXXXXX")"
trap 'rm -rf "$BUILD_DIR"' EXIT

echo "Building tests with $CXX (mode=$MODE, lua=$LUA_PKG)..."

"$CXX" "${CXXFLAGS[@]}" "$SCRIPT_DIR/test_floors.cpp" -o "$BUILD_DIR/test_floors"
"$CXX" "${CXXFLAGS[@]}" "$SCRIPT_DIR/test_labels_cache.cpp" -o "$BUILD_DIR/test_labels_cache"
"$CXX" "${CXXFLAGS[@]}" "$SCRIPT_DIR/test_hook_manager.cpp" -o "$BUILD_DIR/test_hook_manager"
"$CXX" "${CXXFLAGS[@]}" "$SCRIPT_DIR/test_overview_sessions.cpp" -o "$BUILD_DIR/test_overview_sessions"
"$CXX" "${CXXFLAGS[@]}" "${LUA_CFLAGS[@]}" "$SCRIPT_DIR/test_config_lua.cpp" "${LUA_LIBS[@]}" -o "$BUILD_DIR/test_config_lua"

echo ""
"$BUILD_DIR/test_floors"
"$BUILD_DIR/test_labels_cache"
"$BUILD_DIR/test_hook_manager"
"$BUILD_DIR/test_overview_sessions"
"$BUILD_DIR/test_config_lua"
