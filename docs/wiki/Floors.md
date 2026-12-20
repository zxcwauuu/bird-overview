Floors arrange workspaces in a 2D grid in the overview. Each **floor** is a row of `stride` consecutive workspace IDs, and each workspace inside it is a **slot**:

| Floor | Workspaces with `stride = 10` |
| --- | --- |
| 1 | `1`-`10` |
| 2 | `11`-`20` |
| 3 | `21`-`30` |

Workspace `N` belongs to floor `(N - 1) / stride + 1` and slot `(N - 1) % stride + 1`. Special workspaces are excluded; named workspaces appear on Floor 1 (`F1`) in the overview, while floor/slot dispatchers operate on numbered workspaces.

## Enabling floors

```lua
-- hyprland.lua
hl.config({
    plugin = {
        scrolloverview = {
            floors = {
                enabled = true,
                stride = 10,
                gap = -1,
                row_labels = true,
            },
        },
    },
})
```

```ini
# hyprland.conf
plugin {
    scrolloverview {
        floors {
            enabled = true
            stride = 10
            gap = -1
            row_labels = true
        }
    }
}
```

| property | type | description | default |
| --- | --- | --- | --- |
| floors:enabled | bool | arrange workspaces as floors in the overview | `false` |
| floors:stride | int | workspace IDs reserved per floor, [2-100] | `10` |
| floors:gap | int | gap between floors in pixels; `-1` reuses `workspace_gap` (at least `64` px when `workspace_labels` is `true`) | `-1` |
| floors:row_labels | bool | show translucent `F1`, `F2`, ... pill badges pinned at the left monitor edge for each floor | `true` |

All four options can be overridden per monitor, see [Per-monitor configuration](Per-monitor-configuration.md). Close and reopen existing overviews after changing them.

## Keybinds

The `floor`, `movetofloor`, `workspace` and `movetoworkspace` [dispatchers](Dispatchers.md) address workspaces by floor and slot. A typical setup uses `SUPER + <number>` for floors and `ALT + <number>` for slots:

```lua
-- hyprland.lua
for i = 1, 10 do
    local key = tostring(i % 10)

    hl.bind("SUPER + " .. key, function()
        hl.plugin.scrolloverview.floor(tostring(i))
    end)
    hl.bind("SUPER + SHIFT + " .. key, function()
        hl.plugin.scrolloverview.movetofloor(tostring(i))
    end)
    hl.bind("ALT + " .. key, function()
        hl.plugin.scrolloverview.workspace(tostring(i))
    end)
    hl.bind("ALT + SHIFT + " .. key, function()
        hl.plugin.scrolloverview.movetoworkspace(tostring(i))
    end)
end

hl.bind("SUPER + Page_Down", function()
    hl.plugin.scrolloverview.floor("down")
end)
hl.bind("SUPER + Page_Up", function()
    hl.plugin.scrolloverview.floor("up")
end)
```

```ini
# hyprland.conf
bind = SUPER, 1, scrolloverview:floor, 1
bind = SUPER SHIFT, 1, scrolloverview:movetofloor, 1
bind = ALT, 1, scrolloverview:workspace, 1
bind = ALT SHIFT, 1, scrolloverview:movetoworkspace, 1
bind = SUPER, Page_Down, scrolloverview:floor, down
bind = SUPER, Page_Up, scrolloverview:floor, up
```

## Behavior

- Switching floors restores the last active slot you used on the target floor, per monitor. If that slot no longer exists, the lowest existing slot on that monitor and floor is used.
- On multi-monitor setups, switching (or moving a window) to an empty floor on the current monitor automatically skips workspace IDs already owned by other monitors and selects the first free slot (`1..stride`) on that floor (if all `stride` slots on that floor are owned by other monitors, `floor` / `movetofloor` reports an error instead of stealing focus to another monitor).
- Floor switches outside the overview temporarily map `slide*` → `slidevert*` and `slidefade*` → `slidefadevert*` workspace animations (preserving percentage parameters such as `slidefade 20%` → `slidefadevert 20%`), while leaving non-slide animations like `fade` untouched. Your configured animation settings are restored afterward.
- Inside the overview in floors mode, mouse wheel and trackpad scrolling pan across slots and floors; holding `Ctrl` while scrolling (wheel or trackpad) scrolls columns inside a `scrolling`-layout workspace.
- When `floors:row_labels` is `true`, `F1`, `F2`, ... badges render on a subtle dark translucent pill and stay pinned at the left monitor edge while panning right across a floor row. When `workspace_labels` is `true` and `floors:gap` is `-1`, a minimum vertical floor gap of `64px` is reserved automatically so labels do not overlap the row above.
- Missing target workspaces are created on the current monitor.
- `workspace` and `movetoworkspace` with floors enabled accept slots from `1` to `stride` and act on the current floor. With floors disabled they behave like plain workspace numbers.
- `floor` and `movetofloor` always use `floors:stride`, even when `floors:enabled` is `false`.
- When the overview is open, the dispatchers move the overview selection instead of switching workspaces (and you can also step across floors in [Alt+Tab hold mode](ALT-Tab-overview.md) via `overview alttab_floor` / `alttab_floor_prev`). If an overview is currently closing and cannot focus the target workspace, `floor` and `workspace` fall back to Hyprland's standard workspace switch.
- Computed workspace IDs are bounds-checked against `uint32_t` (`1`–`4294967295`) and return a dispatcher error on overflow instead of wrapping around.

[Back to Configuration](Configuration.md)
