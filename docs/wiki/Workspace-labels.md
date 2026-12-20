Workspace labels draw the icons and names of open applications above each workspace card in the overview. Multiple windows of the same application are grouped with a count (for example `Firefox ×2`), distinct applications are separated with `+`, and entries that exceed the card width are truncated with `+ …`.

```lua
-- hyprland.lua
hl.config({
    plugin = {
        scrolloverview = {
            workspace_labels = true,
        },
    },
})
```

```ini
# hyprland.conf
plugin {
    scrolloverview {
        workspace_labels = true
    }
}
```

| property | type | description | default |
| --- | --- | --- | --- |
| workspace_labels | bool | show open app icons and names above each workspace | `false` |

The option can be overridden per monitor in Lua, see [Per-monitor configuration](Per-monitor-configuration.md). Labels are drawn just above each workspace card: in [2D floors](Floors.md) mode with `floors:gap = -1` (auto), a minimum vertical floor gap of `64px` is reserved automatically (`max(workspace_gap, 64)`) so labels do not overlap the row above (an explicit `floors:gap >= 0` is honored as-is; in 1D `vertical` layout, set `workspace_gap`, e.g. `64`–`100`, to leave space above cards). With [2D floors](Floors.md) enabled, `floors:row_labels` additionally renders `F1`, `F2`, ... badges on a subtle dark translucent pill that stays pinned at the left monitor edge while panning right across a floor row.

## Desktop entry & icon resolution

Application names and icon names are resolved from `.desktop` files in `$XDG_DATA_HOME/applications`, `$XDG_DATA_DIRS/applications`, and Flatpak export directories (`~/.local/share/flatpak/exports/share/applications`, `/var/lib/flatpak/exports/share/applications`), matching against `StartupWMClass`, desktop file ID, or `Exec` basename (ignoring generic launcher wrappers such as `env`, `flatpak`, `uwsm`, shells, `python`, `electron`, `node`, or `java`, with a fallback to the window's app ID / class).

Icon themes are read from user settings (`gtk-3.0/settings.ini`, `gtk-4.0/settings.ini`, `kdeglobals`, `qt6ct/qt6ct.conf`, `qt5ct/qt5ct.conf`), falling back to `breeze-dark`, `breeze`, `Adwaita`, and `hicolor` across the `icons` and `pixmaps` directories in `$XDG_DATA_DIRS`, `~/.local/share/icons`, `~/.icons`, `/usr/local/share/icons`, `/usr/share/icons`, `/usr/share/pixmaps`, and Flatpak icon exports.

PNG and SVG icons are supported (`librsvg-2.0` renders SVGs). If no icon is found (or while background decoding is still in flight), only the application name is shown. Both `.desktop`/icon indexing and SVG/PNG decoding run lazily in a bounded background worker with LRU memory caps only when `workspace_labels` is enabled, waking Hyprland's Wayland event loop via `eventfd` so even a static overview redraws as soon as icons are ready. Run `hyprctl reload` to invalidate cached textures and refresh the index after installing new apps or changing your icon theme. Label text is rendered via Pango using `Sans` at medium weight (resolved through your system's `fontconfig` `Sans` alias).

[Back to Configuration](Configuration.md)
