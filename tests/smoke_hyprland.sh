#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 1 ]]; then
    echo "Usage: $0 /path/to/libscrolloverview.so" >&2
    exit 2
fi

PLUGIN_SO="$(readlink -f -- "$1")"
if [[ ! -f "$PLUGIN_SO" || ! -r "$PLUGIN_SO" ]]; then
    echo "Error: plugin not found or unreadable: $PLUGIN_SO" >&2
    exit 2
fi

if ! command -v Hyprland >/dev/null 2>&1 || ! command -v hyprctl >/dev/null 2>&1; then
    echo "Error: Hyprland and hyprctl must be installed in PATH" >&2
    exit 2
fi

# Never connect to the caller's active graphical session.
unset HYPRLAND_INSTANCE_SIGNATURE WAYLAND_DISPLAY DISPLAY XDG_SESSION_ID

RUNTIME_DIR="$(mktemp -d)"
CACHE_DIR="$RUNTIME_DIR/cache"
CONF="$RUNTIME_DIR/hyprland.lua"
LOG="$RUNTIME_DIR/hyprland.log"
mkdir -p "$CACHE_DIR"

HYPR_PID=""
HYPR_SIG=""

hyprctl_priv() {
    XDG_RUNTIME_DIR="$RUNTIME_DIR" \
        XDG_CACHE_HOME="$CACHE_DIR" \
        HYPRLAND_INSTANCE_SIGNATURE="$HYPR_SIG" \
        hyprctl "$@"
}

cleanup() {
    local exit_code=$?
    trap - EXIT INT TERM

    if [[ -n "$HYPR_PID" ]] && kill -0 "$HYPR_PID" 2>/dev/null; then
        if [[ -n "$HYPR_SIG" ]]; then
            hyprctl_priv dispatch 'hl.dsp.exit()' >/dev/null 2>&1 || true
            for _ in $(seq 1 20); do
                if ! kill -0 "$HYPR_PID" 2>/dev/null; then
                    break
                fi
                sleep 0.1
            done
        fi
        if kill -0 "$HYPR_PID" 2>/dev/null; then
            kill "$HYPR_PID" 2>/dev/null || true
            for _ in $(seq 1 10); do
                if ! kill -0 "$HYPR_PID" 2>/dev/null; then
                    break
                fi
                sleep 0.1
            done
        fi
        if kill -0 "$HYPR_PID" 2>/dev/null; then
            kill -9 "$HYPR_PID" 2>/dev/null || true
        fi
        wait "$HYPR_PID" 2>/dev/null || true
    fi

    rm -rf "$RUNTIME_DIR"
    exit "$exit_code"
}
trap cleanup EXIT INT TERM

fail() {
    echo "FAIL: $*" >&2
    if [[ -f "$LOG" ]]; then
        echo "--- Headless Hyprland log tail ---" >&2
        tail -n 40 "$LOG" >&2
    fi
    exit 1
}

write_base_config() {
    cat >"$CONF" <<'EOF'
hl.config({
    misc = {
        disable_hyprland_logo = true,
    },
    debug = {
        enable_stdout_logs = true,
        disable_logs = false,
    },
})
hl.monitor({
    output = "",
    mode = "1280x720@60",
    position = "0x0",
    scale = 1,
})
EOF
}

write_plugin_config() {
    cat >"$CONF" <<'EOF'
hl.config({
    misc = {
        disable_hyprland_logo = true,
    },
    debug = {
        enable_stdout_logs = true,
        disable_logs = false,
    },
    plugin = {
        scrolloverview = {
            workspace_labels = true,
            floors = {
                enabled = true,
                stride = 10,
            },
        },
    },
})
hl.monitor({
    output = "",
    mode = "1280x720@60",
    position = "0x0",
    scale = 1,
})
EOF
}

assert_alive() {
    kill -0 "$HYPR_PID" 2>/dev/null || fail "Headless Hyprland exited unexpectedly"
}

active_ws_id() {
    hyprctl_priv activeworkspace -j | python3 -c 'import json, sys; print(json.load(sys.stdin)["id"])'
}

assert_ws_id() {
    local expected="$1"
    local actual
    actual="$(active_ws_id)"
    [[ "$actual" == "$expected" ]] || fail "Expected active workspace $expected, got $actual"
}

assert_plugin_loaded() {
    local out
    out="$(hyprctl_priv plugin list)"
    grep -q "scrolloverview" <<<"$out" || fail "Expected scrolloverview in plugin list, got: $out"
}

assert_plugin_unloaded() {
    local out
    out="$(hyprctl_priv plugin list)"
    if grep -q "scrolloverview" <<<"$out"; then
        fail "Expected scrolloverview to be unloaded, still present in plugin list: $out"
    fi
}

assert_dispatch_ok() {
    local expr="$1"
    local out
    if ! out="$(hyprctl_priv dispatch "$expr" 2>&1)"; then
        fail "Dispatch failed for '$expr': $out"
    fi
    if [[ "${out//[[:space:]]/}" != "ok" ]]; then
        fail "Dispatch failed for '$expr': $out"
    fi
}

assert_dispatch_error_contains() {
    local expr="$1"
    local needle="$2"
    local out
    local status=0
    out="$(hyprctl_priv dispatch "$expr" 2>&1)" || status=$?
    if [[ $status -eq 0 && "${out//[[:space:]]/}" == "ok" ]]; then
        fail "Expected error for '$expr', got success: $out"
    fi
    grep -qF "$needle" <<<"$out" || fail "Expected error containing '$needle' for '$expr', got: $out"
}

write_base_config

XDG_RUNTIME_DIR="$RUNTIME_DIR" \
    XDG_CACHE_HOME="$CACHE_DIR" \
    AQ_BACKENDS=headless \
    WLR_BACKENDS=headless \
    LIBGL_ALWAYS_SOFTWARE=1 \
    Hyprland -c "$CONF" >"$LOG" 2>&1 &
HYPR_PID=$!

for _ in $(seq 1 100); do
    if ! kill -0 "$HYPR_PID" 2>/dev/null; then
        fail "Headless Hyprland exited before creating its IPC socket"
    fi
    if [[ -d "$RUNTIME_DIR/hypr" ]]; then
        for entry in "$RUNTIME_DIR/hypr"/*; do
            if [[ -S "$entry/.socket.sock" ]]; then
                HYPR_SIG="${entry##*/}"
                break 2
            fi
        done
    fi
    sleep 0.1
done

[[ -n "$HYPR_SIG" ]] || fail "Timed out waiting for headless Hyprland IPC socket in $RUNTIME_DIR/hypr"

echo "[1/6] Load plugin: $PLUGIN_SO"
hyprctl_priv plugin load "$PLUGIN_SO"
assert_plugin_loaded

echo "[2/6] Overview & floor switching + overflow guard"
assert_dispatch_ok 'hl.plugin.scrolloverview.overview("open")'
assert_dispatch_ok 'hl.plugin.scrolloverview.floor("2")'
assert_ws_id 11
assert_dispatch_ok 'hl.plugin.scrolloverview.floor("1")'
assert_ws_id 1
assert_dispatch_error_contains 'hl.plugin.scrolloverview.floor("429496731")' 'exceeds maximum workspace ID'
ws_after_overflow="$(active_ws_id)"
[[ "$ws_after_overflow" != "5" ]] || fail "Floor overflow wrapped active workspace to 5"
[[ "$ws_after_overflow" == "1" ]] || fail "Expected active workspace to stay 1 after overflow error, got $ws_after_overflow"
assert_dispatch_ok 'hl.plugin.scrolloverview.overview("close")'

echo "[3/6] Alt+Tab open/close"
assert_dispatch_ok 'hl.plugin.scrolloverview.overview("alttab")'
assert_dispatch_ok 'hl.plugin.scrolloverview.overview("close")'

echo "[4/6] Config reload"
write_plugin_config
hyprctl_priv reload
config_errors="$(hyprctl_priv configerrors)"
[[ -z "${config_errors//[[:space:]]/}" ]] || fail "Config errors after reload: $config_errors"
assert_plugin_loaded

echo "[5/6] Unload plugin"
hyprctl_priv plugin unload "$PLUGIN_SO"
assert_plugin_unloaded
assert_alive

echo "[6/6] Re-load & second unload"
hyprctl_priv plugin load "$PLUGIN_SO"
assert_plugin_loaded
assert_dispatch_ok 'hl.plugin.scrolloverview.floor("2")'
assert_ws_id 11
assert_dispatch_ok 'hl.plugin.scrolloverview.overview("open")'
assert_dispatch_ok 'hl.plugin.scrolloverview.overview("close")'
hyprctl_priv plugin unload "$PLUGIN_SO"
assert_plugin_unloaded
assert_alive

echo "Clean shutdown"
hyprctl_priv dispatch 'hl.dsp.exit()' >/dev/null
wait "$HYPR_PID" || true
HYPR_PID=""

echo "PASS: all headless Hyprland smoke checks succeeded"
