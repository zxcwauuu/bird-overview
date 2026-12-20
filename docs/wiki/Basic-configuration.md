The configuration below is a balanced starting point with workspace spacing, both wallpaper layers, blur, shadows, workspace labels, optional 2D floors, a `SUPER + g` overview toggle, and `ALT + TAB` hold-to-cycle switching. Adjust individual values to match your workflow.

## Configuration

### Hyprlang

```ini
# ~/.config/hypr/hyprland.conf
plugin {
    scrolloverview {
        gesture_distance = 300 # how far is the "max" for the gesture
        scale = 0.5            # preferred overview scale
        workspace_gap = 100
        layout = vertical      # vertical, horizontal, or auto (per-monitor orientation)
        wallpaper = 2          # 0: global only, 1: per-workspace only, 2: both
        wallpaper_layer = auto # auto, background, or bottom
        blur = true            # blur only the main overview wallpaper
        workspace_labels = true

        floors {
            enabled = false
            stride = 10
            gap = -1
            row_labels = true
        }

        shadow {
            enabled = true
            range = 50
        }
    }
}

# Toggle ScrollOverview with SUPER+g
bind = SUPER, g, scrolloverview:overview, toggle all

# Hold-to-cycle Alt+Tab overview (forward, reverse, floor)
bind = ALT, TAB, scrolloverview:overview, alttab all
bind = ALT SHIFT, TAB, scrolloverview:overview, alttab_prev all
bind = ALT, grave, scrolloverview:overview, alttab_floor all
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
            layout = "vertical",    -- vertical, horizontal, or auto (per-monitor orientation)
            wallpaper = 2,          -- 0: global only, 1: per-workspace only, 2: both
            wallpaper_layer = "auto", -- auto, background, or bottom
            blur = true,            -- blur only the main overview wallpaper
            workspace_labels = true,

            floors = {
                enabled = false,
                stride = 10,
                gap = -1,
                row_labels = true,
            },

            shadow = {
                enabled = true,
                range = 50,
            },
        },
    },
})

-- Toggle ScrollOverview with SUPER+g
hl.bind("SUPER + g", function()
    hl.plugin.scrolloverview.overview("toggle all")
end)

-- Hold-to-cycle Alt+Tab overview (forward, reverse, floor)
hl.bind("ALT + TAB", function()
    hl.plugin.scrolloverview.overview("alttab all")
end)
hl.bind("ALT + SHIFT + TAB", function()
    hl.plugin.scrolloverview.overview("alttab_prev all")
end)
hl.bind("ALT + grave", function()
    hl.plugin.scrolloverview.overview("alttab_floor all")
end)
```

## Properties

| property | type | description | default |
| --- | --- | --- | --- |
| gesture_distance | number | how far is the max for the gesture | `200` |
| scale | float | overview scale, [0.1–0.9] | `0.5` |
| workspace_gap | number | gap between visible workspaces in the overview, in pixels | `0` |
| layout | string | overview layout: `vertical`, `horizontal`, or `auto`; auto uses horizontal on portrait monitors and vertical on landscape monitors (when `floors:enabled` is `true`, workspaces use a 2D floors grid) | `vertical` |
| cross_monitor_drag | bool | enable cross-monitor overview dragging and Hyprland move-drag adoption; does not affect `open all`, `toggle all`, or manually opened overviews | `false` |
| submap_name | string | name of the [keybind submap](Keybind-submap.md) that the overview activates while it is open; global only, cannot be set per monitor | `scrolloverview` |
| wallpaper | int | wallpaper mode: `0` global only, `1` per-workspace only, `2` both | `0` |
| wallpaper_layer | string | which layer holds the wallpaper: `auto` detects a full-screen surface without an exclusive zone on `BACKGROUND` or `BOTTOM`; `background` or `bottom` restricts detection to that layer | `auto` |
| blur | bool | blur the main overview wallpaper without blurring workspace wallpapers | `false` |
| workspace_labels | bool | show open app icons and names above each workspace; see [Workspace labels](Workspace-labels.md) | `false` |
| floors | structure | 2D vertical floors subcategory; see below and [2D floors](Floors.md) | see below |
| input | structure | input configuration subcategory; accepts a structure containing the properties listed below | see below |
| shadow | structure | shadow configuration subcategory; accepts a structure containing the properties listed below | see below |

### Subcategory `floors`

Groups numbered workspaces into horizontal rows (`1..stride`, `stride+1..2*stride`, ...) stacked vertically as floors. See [2D floors](Floors.md) for keybinds and floor dispatchers.

| property | type | description | default |
| --- | --- | --- | --- |
| enabled | bool | enable 2D vertical floors layout in the overview | `false` |
| stride | int | workspace IDs reserved per floor, [2–100] | `10` |
| gap | int | vertical gap between floors in pixels; `-1` reuses `workspace_gap` (at least `64` px when `workspace_labels` is `true`) | `-1` |
| row_labels | bool | draw translucent `F1`, `F2`, ... pill badges pinned at the left monitor edge for each floor row in the overview | `true` |

### Subcategory `input`

ScrollOverview respects Hyprland's global `input.left_handed` and `input.touchpad.scroll_factor` settings. The `left_handed` override and `touchpad_scroll_factor` multiplier below let you adjust their behavior inside the overview only, without changing the global input configuration.

| property | type | description | default |
| --- | --- | --- | --- |
| left_handed | int | swap left and right mouse button actions in overview: `0` disabled, `1` enabled, `2` follow `input:left_handed` | `2` (`input:left_handed`) |
| scroll_event_delay | number | in ms, minimum delay between discrete scroll steps | `200` |
| touchpad_scroll_factor | float | overview touchpad workspace scroll distance multiplier | `1` |
| scrolling_mode | int | mouse wheel behavior in 1D layouts: `0` layout-aware default, `1` inverted, `2` vertical scroll changes workspace and horizontal scroll changes columns, `3` vertical scroll changes columns and horizontal scroll changes workspace (in [2D floors](Floors.md) mode, wheel/trackpad scrolling pans slots and floors, while holding `Ctrl` scrolls `scrolling`-layout columns) | `0` |
| drag_mode | int | mouse drag behavior: `0` main button drags windows and middle button pans scrolling workspaces, `1` main button pans scrolling workspaces and middle button drags windows | `0` |
| drag_threshold | int | movement threshold in pixels before a mouse press becomes drag/pan/resize instead of click; `0` disables the threshold | `10` |

### Subcategory `shadow`

Controls the shadow around each workspace card. `enabled` defaults to `false`; all other unset values fall back to `decoration.shadow.*`.

| property | type | description | default |
| --- | --- | --- | --- |
| enabled | bool | draw a shadow around each workspace card | `false` |
| range | int | shadow range in layout px | `decoration.shadow.range` |
| render_power | int | shadow falloff power | `decoration.shadow.render_power` |
| color | color or gradient | shadow color or gradient | `decoration.shadow.color` |

## Gestures

The overview can be opened and closed with a trackpad swipe gesture.

### Hyprlang

Use the `scrolloverview-gesture` keyword (`<fingers>, <direction>[, mod:<MOD>][, scale:<FLOAT>][, disable_inhibit], overview|unset`):

```ini
# hyprland.conf
scrolloverview-gesture = 3, vertical, overview
scrolloverview-gesture = 4, vertical, mod:SUPER, scale:1.5, overview
scrolloverview-gesture = 4, vertical, disable_inhibit, overview
scrolloverview-gesture = 3, vertical, unset
```

### Lua

Call `hl.plugin.scrolloverview.gesture({ ... })` from your Lua configuration:

```lua
-- hyprland.lua
hl.plugin.scrolloverview.gesture({ fingers = 3, direction = "vertical" })
hl.plugin.scrolloverview.gesture({ fingers = 4, direction = "vertical", mod = "SUPER", scale = 1.5 })
hl.plugin.scrolloverview.gesture({ fingers = 4, direction = "vertical", disable_inhibit = true })
hl.plugin.scrolloverview.gesture({ fingers = 3, direction = "vertical", action = "unset" })
```

| field | type | description | default |
| --- | --- | --- | --- |
| fingers | number | finger count (2–9) | required |
| direction | string | swipe direction (`up`, `down`, `left`, `right`, `vertical`, `horizontal`, …) | required |
| action | string | `overview` to register, `unset` to remove (explicitly required in Hyprlang; defaults to `overview` in Lua) | `overview` |
| mod | string | modifier mask held during the gesture (e.g. `SUPER`) | none |
| scale | number | gesture delta scale, [0.1–10] | `1.0` |
| disable_inhibit | bool | fire the gesture even when an app inhibits gestures | `false` |

[Back to Configuration](Configuration.md)
