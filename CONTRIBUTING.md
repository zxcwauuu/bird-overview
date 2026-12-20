# Contributing

This project is a fork of [yayuuu/hyprland-scroll-overview](https://github.com/yayuuu/hyprland-scroll-overview).
It keeps the niri-like scrollable overview from upstream and adds 2D floors, an
Alt+Tab hold mode, and workspace labels. Contributions are welcome: fixes,
cleanup, and small functional improvements can go straight to a pull request.
Larger feature ideas should be discussed in an issue first so the plugin does not
drift too far from the scope of the niri overview.

Bugs in the core overview (scrolling, gestures, wallpaper layers, drag and drop,
per-monitor options) usually originate upstream. If a bug also reproduces with the
upstream plugin, please consider reporting it there as well.

## Bug Reports and Fixes

Bug fixes take priority over new functionality.

If you find a bug, try to narrow down which Hyprland config option causes or
exposes it, and include:

- your Hyprland version (`hyprctl version`) and whether you use a Hyprlang or Lua config;
- the `plugin { scrolloverview { ... } }` / `hl.config` section;
- whether floors (`floors:enabled`), `workspace_labels`, or `alttab` are involved;
- relevant lines from the Hyprland log (`hyprctl rollinglog`).

Most bugs come from configuration combinations that cannot all be tested after
every change.

## Building

The plugin must be built against the headers of the Hyprland version you run.
Required development packages: `hyprland`, `pixman-1`, `libdrm`, `pangocairo`,
`librsvg-2.0`, `libinput`, `libudev`, `wayland-server`, `xkbcommon`, `lua5.4`
(or `lua >= 5.4`) and `pkg-config`.

```bash
make            # Makefile build (also used by hyprpm and the Nix flake)
cmake -B build && cmake --build build
meson setup build && meson compile -C build
```

When adding a source file, add it to the `Makefile` (CMake and Meson glob `*.cpp`)
and add any new `pkg-config` dependency to `Makefile`, `CMakeLists.txt`,
`meson.build` and `flake.nix`.

## Testing

```bash
./tests/run_tests.sh
./tests/run_tests.sh --sanitize
./tests/run_tests.sh --tsan
```

All function hooks and signal listeners are managed via `HookManager`
(`HookManager.hpp/.cpp`), and Hyprland internal/private access is isolated in
`HyprlandCompat.cpp`.

## Development Notes

Changes should not break rendering on HDR outputs, vertical and horizontal
monitors, or high refresh rates. Hyprland's own HDR support is still evolving;
the plugin uses the same Hyprland functions and does not try to work around
missing Hyprland features.

Gesture behavior is hard to test without a touchpad that supports multi-finger
gestures, so pull requests that improve gestures are especially welcome.
