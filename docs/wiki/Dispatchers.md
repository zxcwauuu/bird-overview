Dispatchers are runtime actions exposed by ScrollOverview for controlling the overview, switching floors and workspace slots, navigating inside the overview, and acting on windows.

- In **Hyprlang** (`hyprland.conf`), invoke them as `scrolloverview:<dispatcher>, <arg>`.
- In **Lua** (`hyprland.lua`), invoke them as `hl.plugin.scrolloverview.<dispatcher>("<arg>")`.
- Over **CLI / IPC**, use `hyprctl dispatch scrolloverview:<dispatcher> "<arg>"` (works with both Hyprlang and Lua configs).

## Usage examples

### Hyprlang keybinds

```ini
# hyprland.conf
bind = SUPER, g, scrolloverview:overview, toggle all
bind = ALT, TAB, scrolloverview:overview, alttab all
bind = ALT SHIFT, TAB, scrolloverview:overview, alttab_prev all
bind = ALT, grave, scrolloverview:overview, alttab_floor all

bind = ALT, 1, scrolloverview:workspace, 1
bind = ALT SHIFT, 1, scrolloverview:movetoworkspace, 1
bind = ALT CTRL, 1, scrolloverview:movetoworkspace, 1 silent

bind = SUPER, 1, scrolloverview:floor, 1
bind = SUPER SHIFT, 1, scrolloverview:movetofloor, 1
bind = SUPER, Page_Down, scrolloverview:floor, down
bind = SUPER, Page_Up, scrolloverview:floor, up
```

### Lua keybinds

```lua
-- hyprland.lua
hl.bind("SUPER + g", function()
    hl.plugin.scrolloverview.overview("toggle all")
end)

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
    local slot = tostring(i)
    local key = tostring(i % 10)

    hl.bind("ALT + " .. key, function()
        hl.plugin.scrolloverview.workspace(slot)
    end)
    hl.bind("ALT + SHIFT + " .. key, function()
        hl.plugin.scrolloverview.movetoworkspace(slot)
    end)
    hl.bind("SUPER + " .. key, function()
        hl.plugin.scrolloverview.floor(slot)
    end)
    hl.bind("SUPER + SHIFT + " .. key, function()
        hl.plugin.scrolloverview.movetofloor(slot)
    end)
end
```

For navigation and window-action binds used while the overview is open, see [Keybind submap](Keybind-submap.md).

### CLI

Use standard `hyprctl dispatch` syntax from scripts, bars, or launchers:

```bash
hyprctl dispatch scrolloverview:overview "toggle all"
hyprctl dispatch scrolloverview:floor down
hyprctl dispatch scrolloverview:workspace 2
hyprctl dispatch scrolloverview:navigate left
hyprctl dispatch scrolloverview:window close
```

## Available dispatchers

### `scrolloverview:overview` / `hl.plugin.scrolloverview.overview`

Controls the overview state.

| option | description |
| --- | --- |
| `toggle [monitor\|all]` | toggle the active monitor, a named monitor, or every monitor |
| `open [monitor\|all]` | open on the active monitor, a named monitor, or every monitor (aliases: `on`, `enable`) |
| `close [monitor\|all]` | close every overview by default, or only the named monitor (aliases: `off`, `disable`) |
| `select` | select the workspace under the cursor |
| `alttab [monitor\|all]` | open the overview in [Alt+Tab hold mode](ALT-Tab-overview.md) on the first press, or step across workspaces (ping-pong, reversing at edges) on subsequent presses while open |
| `alttab_prev [monitor\|all]` | open the overview in [Alt+Tab hold mode](ALT-Tab-overview.md) on the first press, or step backward across workspaces (reversing at the first workspace) on subsequent presses while open |
| `alttab_floor [monitor\|all]` | open the overview in [Alt+Tab hold mode](ALT-Tab-overview.md) on the first press, or step across floor rows (ping-pong, reversing at top/bottom, when `floors:enabled` is `true`) while open |
| `alttab_floor_prev [monitor\|all]` | open the overview in [Alt+Tab hold mode](ALT-Tab-overview.md) on the first press, or step upward across floor rows (reversing at the top floor, when `floors:enabled` is `true`) while open |

For example, `toggle DP-1` targets only `DP-1`, while `toggle all` opens all missing overviews or closes them when they are all already open. A bare `toggle` targets only the active monitor, and a bare `close` closes all open overviews.

### `scrolloverview:floor` / `hl.plugin.scrolloverview.floor`

Switches the active monitor to another floor (`floors:stride` workspaces per floor), restoring the last active slot remembered on that `(monitor, floor)`. When the target floor has no existing workspace on the current monitor, workspace IDs already owned by other monitors are skipped automatically in favor of the first free slot (`1..stride`) on that floor. Outside the overview, vertical floor changes temporarily map `slide*` → `slidevert*` and `slidefade*` → `slidefadevert*` workspace animations (preserving percentage parameters and leaving non-slide animations like `fade` untouched) without modifying your permanent animation configuration; inside an open overview, the selection moves to the target workspace in place.

| option | description |
| --- | --- |
| `<N>` | switch to floor `N` (`1`, `2`, ...) |
| `up` / `prev` | switch to the floor above (`max(1, current - 1)`) |
| `down` / `next` | switch to the floor below (`current + 1`) |

### `scrolloverview:movetofloor` / `hl.plugin.scrolloverview.movetofloor`

Moves the focused window to the remembered slot on the target floor (or, on an empty target floor for the current monitor, the first free slot in `1..stride` not owned by another monitor).

| option | description |
| --- | --- |
| `<N> [silent]` | move the focused window to floor `N`; append `silent` to stay on the current workspace |
| `up \| prev [silent]` | move the focused window one floor up |
| `down \| next [silent]` | move the focused window one floor down |

### `scrolloverview:workspace` / `hl.plugin.scrolloverview.workspace`

Switches to a 1-based workspace slot.

| option | description |
| --- | --- |
| `<slot>` | when `floors:enabled` is `true`, switch to slot `1..stride` on the current floor (`(floor - 1) * stride + slot`); when `floors:enabled` is `false`, switch to numbered workspace `<slot>` |

### `scrolloverview:movetoworkspace` / `hl.plugin.scrolloverview.movetoworkspace`

Moves the focused window to a 1-based workspace slot.

| option | description |
| --- | --- |
| `<slot> [silent]` | move the focused window to slot `<slot>` on the current floor (or numbered workspace `<slot>` when `floors:enabled` is `false`); append `silent` to keep focus on the current workspace |

### `scrolloverview:navigate` / `hl.plugin.scrolloverview.navigate`

Moves the overview selection/focus between windows in the current workspace. If there are no more windows in that direction, it selects the next workspace in that direction (supporting horizontal slots and vertical floors in [2D floors](Floors.md) mode, or the configured layout axis in 1D mode).

| option | description |
| --- | --- |
| `left` | move selection left |
| `right` | move selection right |
| `up` | move selection up |
| `down` | move selection down |

### `scrolloverview:window` / `hl.plugin.scrolloverview.window`

Acts on the window under the mouse cursor.

| option | description |
| --- | --- |
| `select` | focus/select the window under the mouse cursor |
| `close` | close the window under the mouse cursor |

[Back to Configuration](Configuration.md)
