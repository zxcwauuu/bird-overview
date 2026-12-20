# bird-overview

`bird-overview` is a niri-style scrollable overview plugin for Hyprland with **2D floors**, an **Alt+Tab hold mode**, and **workspace app labels**.

Fork of [yayuuu/hyprland-scroll-overview](https://github.com/yayuuu/hyprland-scroll-overview) (originally based on Vaxry's `hyprexpo`). The internal plugin name remains `scrolloverview` (`scrolloverview.so`, `plugin:scrolloverview:*`, `hl.plugin.scrolloverview.*`) for drop-in compatibility with upstream configs.

https://github.com/user-attachments/assets/ec78f47c-dd42-408b-a43a-fd71fd5d58e4

*(Upstream demo of the base overview; floors, Alt+Tab hold mode, and workspace labels are additions of this fork.)*

## What's Different From Upstream

- **2D Floors (`floors:enabled`)**: groups numbered workspaces into rows of `stride` workspaces (e.g., Floor 1 = `1–10`, Floor 2 = `11–20`), with 2D overview navigation, per-`(monitor, floor)` slot memory, and new dispatchers (`floor`, `movetofloor`, `workspace`, `movetoworkspace`).
- **Smart vertical floor animations**: floor switches temporarily map `slide*` → `slidevert*` and `slidefade*` → `slidefadevert*` (preserving `%` values) without touching `fade` or already vertical animation styles.
- **Built-in Alt+Tab hold mode**: `overview alttab`, `alttab_prev`, `alttab_floor`, and `alttab_floor_prev` open the overview, cycle with wrap-around, and commit on modifier release. Auto-detects the held modifier (`Alt`, `Super`, or `Ctrl`) and avoids `Alt+Shift` layout-switching conflicts.
- **Workspace labels & floor badges**: renders open app icons (SVG/PNG via `librsvg`/`cairo`) and names above workspaces (`workspace_labels`), plus translucent `F1`, `F2`, ... badges pinned to the left monitor edge (`floors:row_labels`).
- **Multi-monitor & scrolling-layout polish**: empty-floor switching skips workspace IDs owned by other monitors; `Ctrl + scroll` scrolls columns in Hyprland's `scrolling` layout even while floors mode is enabled.

## Installation

### Using Hyprpm (recommended)

1. Install the build dependencies (`hyprland` headers, `pkg-config`, `pixman-1`, `libdrm`, `pangocairo`, `librsvg-2.0`, `libinput`, `libudev`, `wayland-server`, `xkbcommon`, `lua5.4 >= 5.4`).
2. Add the plugin repository:
   ```bash
   hyprpm add https://github.com/zxcwauuu/bird-overview.git
   ```
3. Build and fetch dependencies:
   ```bash
   hyprpm update
   ```
4. Enable the plugin:
   ```bash
   hyprpm enable scrolloverview
   ```
5. Configure and enjoy.

### Building from Source

```bash
git clone https://github.com/zxcwauuu/bird-overview.git
cd bird-overview
make                                         # produces ./scrolloverview.so
hyprctl plugin load "$(pwd)/scrolloverview.so"
```

CMake (`cmake -B build && cmake --build build`), Meson (`meson setup build && meson compile -C build`), and Nix (`nix build .#scrolloverview`) are also supported. See the [Installation guide](docs/wiki/Installation.md) for NixOS, auto-loading on startup, and distro package names.

## Configuration

### Hyprlang

```ini
# ~/.config/hypr/hyprland.conf
plugin {
    scrolloverview {
        gesture_distance = 300 # how far is the "max" for the gesture
        scale = 0.5            # preferred overview scale
        workspace_gap = 100
        layout = horizontal    # vertical, horizontal, or auto (per-monitor orientation)
        wallpaper = 2          # 0: global only, 1: per-workspace only, 2: both
        wallpaper_layer = auto # auto, background, or bottom
        blur = true            # blur only the main overview wallpaper
        workspace_labels = true

        floors {
            enabled = true
            stride = 10        # workspaces per floor (2-100)
            gap = -1           # -1 reuses workspace_gap (min 64px with workspace_labels)
            row_labels = true  # F1, F2, ... badges pinned at the left edge
        }

        shadow {
            enabled = true
            range = 50
        }
    }
}

# Toggle overview with SUPER+g
bind = SUPER, g, scrolloverview:overview, toggle all

# Alt+Tab hold mode (works with ALT, SUPER, or CTRL)
bind = ALT, TAB, scrolloverview:overview, alttab all
bind = ALT SHIFT, TAB, scrolloverview:overview, alttab_prev all
bind = ALT, grave, scrolloverview:overview, alttab_floor all

# Workspaces within the current floor (1..10)
bind = ALT, 1, scrolloverview:workspace, 1
bind = ALT SHIFT, 1, scrolloverview:movetoworkspace, 1

# Floors
bind = SUPER, 1, scrolloverview:floor, 1
bind = SUPER SHIFT, 1, scrolloverview:movetofloor, 1
bind = SUPER, Page_Down, scrolloverview:floor, down
bind = SUPER, Page_Up, scrolloverview:floor, up
```

### Lua

```lua
-- ~/.config/hypr/hyprland.lua
hl.config({
    plugin = {
        scrolloverview = {
            gesture_distance = 300, -- how far is the "max" for the gesture
            scale = 0.5,            -- preferred overview scale
            workspace_gap = 100,
            layout = "horizontal",  -- vertical, horizontal, or auto (per-monitor orientation)
            wallpaper = 2,          -- 0: global only, 1: per-workspace only, 2: both
            wallpaper_layer = "auto", -- auto, background, or bottom
            blur = true,            -- blur only the main overview wallpaper
            workspace_labels = true,

            floors = {
                enabled = true,
                stride = 10,        -- workspaces per floor (2-100)
                gap = -1,           -- -1 reuses workspace_gap (min 64px with workspace_labels)
                row_labels = true,  -- F1, F2, ... badges pinned at the left edge
            },

            shadow = {
                enabled = true,
                range = 50,
            },
        },
    },
})

-- Toggle overview with SUPER+g
hl.bind("SUPER + g", function()
    hl.plugin.scrolloverview.overview("toggle all")
end)

-- Alt+Tab hold mode (works with ALT, SUPER, or CTRL)
hl.bind("ALT + TAB", function()
    hl.plugin.scrolloverview.overview("alttab all")
end)
hl.bind("ALT + SHIFT + TAB", function()
    hl.plugin.scrolloverview.overview("alttab_prev all")
end)
hl.bind("ALT + grave", function()
    hl.plugin.scrolloverview.overview("alttab_floor all")
end)

for i = 1, 10 do
    local key = tostring(i % 10)

    -- Workspaces within the current floor
    hl.bind("ALT + " .. key, function()
        hl.plugin.scrolloverview.workspace(tostring(i))
    end)
    hl.bind("ALT + SHIFT + " .. key, function()
        hl.plugin.scrolloverview.movetoworkspace(tostring(i))
    end)

    -- Floors
    hl.bind("SUPER + " .. key, function()
        hl.plugin.scrolloverview.floor(tostring(i))
    end)
    hl.bind("SUPER + SHIFT + " .. key, function()
        hl.plugin.scrolloverview.movetofloor(tostring(i))
    end)
end
```

### New Options & Dispatchers

| Option | Default | Description |
| --- | --- | --- |
| `workspace_labels` | `false` | Show open app icons and names above each workspace. |
| `floors:enabled` | `false` | Arrange workspaces in a 2D floor grid. |
| `floors:stride` | `10` | Number of workspace IDs per floor (`2`-`100`). |
| `floors:gap` | `-1` | Vertical gap between floors (`-1` reuses `workspace_gap`, minimum `64px` with `workspace_labels`). |
| `floors:row_labels` | `true` | Show `F1`, `F2`, ... badges pinned at the left monitor edge in floors mode. |

| Dispatcher | Arguments | Description |
| --- | --- | --- |
| `overview` | `toggle \| open \| close \| select \| alttab \| alttab_prev \| alttab_floor \| alttab_floor_prev [monitor\|all]` | Control the overview or step in hold-to-cycle mode. |
| `floor` | `<N> \| up \| down \| prev \| next` | Switch floor, restoring the last active slot on that floor. |
| `movetofloor` | `<N> \| up \| down \| prev \| next [silent]` | Move the active window to target floor. |
| `workspace` | `<slot>` | Switch to slot `<slot>` on the current floor (plain workspace `<slot>` if floors are off). |
| `movetoworkspace` | `<slot> [silent]` | Move the active window to slot `<slot>` on the current floor. |
| `navigate` | `left \| right \| up \| down` | Move overview selection. |
| `window` | `select \| close` | Select or close the window under the cursor. |

Set `cross_monitor_drag = true` to drag windows between monitors through the overview and adopt Hyprland move drags when another overview is open (defaults to `false`).

## Good to Know

- **Drop-in replacement for `scrolloverview`**: disable or remove the upstream `scrolloverview` plugin before enabling this fork — Hyprland cannot load two overview plugins at the same time.
- **Workspace IDs & floors**: workspace `N` maps to floor `(N - 1) / stride + 1`, slot `(N - 1) % stride + 1`. Named workspaces appear on Floor 1 (`F1`), special workspaces are excluded. On multi-monitor setups, switching to a floor that has no workspace on the current monitor picks the first slot not owned by another monitor.
- **Alt+Tab & custom submaps**: the held modifier (`Alt`, `Super`, or `Ctrl`) is detected automatically on open (`AltGr` / `ISO_Level3_Shift` is ignored). If you configure a custom `submap_name`, bind your `alttab*` keys as universal (`bindu` in Hyprlang / `{ submap_universal = true }` in Lua) so repeated presses fire while the submap is active.
- **Mouse / trackpad in floors mode**: vertical wheel steps floors, horizontal wheel or `Shift + wheel` steps workspaces horizontally, 2D trackpad pans freely, and `Ctrl + scroll` scrolls columns on `scrolling`-layout workspaces.
- **App icons & reloads**: `workspace_labels` searches `$XDG_DATA_HOME` and `$XDG_DATA_DIRS` (including NixOS profiles and Flatpak exports). Desktop/icon indexing and SVG/PNG decoding run lazily in a bounded background worker with LRU caches and `eventfd` redraw wakeup (so disabled `workspace_labels` starts no worker and open overviews do not stall on disk I/O). Run `hyprctl reload` to invalidate label textures and refresh the cache after installing new apps or changing your icon theme.
- **Gestures, Alt+Tab & unload hygiene**: interrupted trackpad gestures restore the previous overview state without committing selection, `open` reopens a closing overview, `Alt+Tab` release closes only participating monitors, and unloading removes only the plugin's own registered gestures.
- **Hyprland updates**: the plugin hooks Hyprland internals (isolated in `HyprlandCompat`) and must be rebuilt (`hyprpm update` or `make clean && make`) after every Hyprland update.

## Testing

```bash
./tests/run_tests.sh              # C++23 unit tests (Release)
./tests/run_tests.sh --sanitize   # ASan + UBSan
./tests/run_tests.sh --tsan       # ThreadSanitizer
```

See [tests/README.md](tests/README.md) for suite details and the isolated `tests/smoke_hyprland.sh` helper.

## Documentation

Complete guides live in [docs/wiki](docs/wiki/Home.md):

- [Installation](docs/wiki/Installation.md) — Hyprpm, Make, CMake, Meson, NixOS
- [Floors](docs/wiki/Floors.md) — 2D floor layout, animations, multi-monitor behavior
- [ALT + Tab overview](docs/wiki/ALT-Tab-overview.md) — hold-to-cycle setup and submaps
- [Workspace labels](docs/wiki/Workspace-labels.md) — app icons, themes, and gap tuning
- [Basic configuration](docs/wiki/Basic-configuration.md), [Advanced configuration](docs/wiki/Advanced-configuration.md), [Per-monitor configuration](docs/wiki/Per-monitor-configuration.md)
- [Dispatchers](docs/wiki/Dispatchers.md), [Keybind submap](docs/wiki/Keybind-submap.md), [Wallpaper layers](docs/wiki/Wallpaper-layers.md)

## Supported plugins

- `hyprbars`

## Credits & License

- Original plugin: [yayuuu/hyprland-scroll-overview](https://github.com/yayuuu/hyprland-scroll-overview) (based on Vaxry's `hyprexpo`).
- Licensed under the BSD 3-Clause License — see [LICENSE](LICENSE).
- Contributions are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md).
