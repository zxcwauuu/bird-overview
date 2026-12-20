ScrollOverview includes a built-in **Alt+Tab hold-to-cycle mode** (`overview alttab`, `alttab_prev`, `alttab_floor`, `alttab_floor_prev`) that works out of the box in both Hyprlang and Lua configurations, with or without [2D floors](Floors.md). If you prefer cycling column-by-column inside workspaces via Lua, an optional custom Lua module is also included below.

## Built-in hold mode (`alttab*`)

Bind your preferred modifier + key combinations to `overview` with `alttab`, `alttab_prev`, `alttab_floor`, or `alttab_floor_prev` (append `all` to open on every monitor, or `<monitor>` to target a specific monitor):

### Hyprlang

```ini
# ~/.config/hypr/hyprland.conf
bind = ALT, TAB, scrolloverview:overview, alttab all
bind = ALT SHIFT, TAB, scrolloverview:overview, alttab_prev all
bind = ALT, grave, scrolloverview:overview, alttab_floor all
bind = ALT SHIFT, grave, scrolloverview:overview, alttab_floor_prev all
```

### Lua

```lua
-- ~/.config/hypr/hyprland.lua
hl.bind("ALT + TAB", function()
    hl.plugin.scrolloverview.overview("alttab all")
end)
hl.bind("ALT + SHIFT + TAB", function()
    hl.plugin.scrolloverview.overview("alttab_prev all")
end)
hl.bind("ALT + grave", function()
    hl.plugin.scrolloverview.overview("alttab_floor all")
end)
hl.bind("ALT + SHIFT + grave", function()
    hl.plugin.scrolloverview.overview("alttab_floor_prev all")
end)
```

### Actions

| action | description |
| --- | --- |
| `alttab [monitor\|all]` | open hold mode on first press; step across workspaces (ping-pong, reversing at edges) while open |
| `alttab_prev [monitor\|all]` | open hold mode on first press; step backward across workspaces (reversing at the first workspace) while open |
| `alttab_floor [monitor\|all]` | open hold mode on first press; step across floors (ping-pong, reversing at top/bottom) while open |
| `alttab_floor_prev [monitor\|all]` | open hold mode on first press; step upward across floors (reversing at the top floor) while open |

### How it works

- **First press:** any `alttab*` action opens the overview on the current workspace without jumping away, and auto-detects the currently held modifier (`Alt`, `Super`, or `Ctrl`). You can bind hold mode to `ALT + TAB`, `SUPER + TAB`, or `CTRL + TAB` and it will commit when that modifier is released.
- **Workspace cycling (`alttab` / `alttab_prev`):** subsequent `alttab` presses while holding the modifier step across workspaces on the current floor (or across all workspaces in 1D mode) starting right and reversing direction at the first and last workspace (ping-pong). `alttab_prev` steps backward and reverses at the first workspace.
- **Floor cycling (`alttab_floor` / `alttab_floor_prev`):** when `floors:enabled` is `true` and multiple floor rows are open, `alttab_floor` steps across floors starting downward and reversing direction at the bottom and top floors (ping-pong, selecting that floor row's anchor slot and resetting horizontal direction to right). `alttab_floor_prev` steps upward and reverses at the top floor. In 1D mode (`floors:enabled = false`) or with a single floor row, floor-step actions are a no-op. Because floor stepping uses explicit actions instead of intercepting `Alt + Shift`, there is no conflict with `grp:alt_shift_toggle` layout switching, `ALT + SHIFT + TAB`, or `ALT + SHIFT + 1..0` window-move bindings.
- **Releasing the held modifier:** closes the overview and focuses the selected workspace/window.
- **Keyboard layout independence:** modifier release matches both XKB keysyms and Linux evdev keycodes (`Alt`, `Super`, `Ctrl`). On European layouts, `AltGr` (`ISO_Level3_Shift`) is excluded so releasing `AltGr` is never misread as `Alt`.

> [!NOTE]
> If you define a custom `scrolloverview` [keybind submap](Keybind-submap.md), hold-modifier release is still detected automatically while the submap is active. Mark your `alttab*` binds universal (`bindu` in Hyprlang, e.g. `bindu = ALT, TAB, scrolloverview:overview, alttab all`, or `{ submap_universal = true }` in Lua) or repeat them inside the submap so subsequent presses continue firing while the overview is open.

## Custom Lua column-cycling module (optional)

If you use a Lua configuration with a custom submap, or want `ALT + Tab` to step through individual windows/columns inside workspaces via `navigate("right")` and wrap back to the first column, create `~/.config/hypr/scripts/alttab.lua`:

```lua
local M = {}

local openedByAltTab = false

local function object_value(value, key)
    if value == nil then
        return nil
    end

    local ok, result = pcall(function()
        return value[key]
    end)

    return ok and result or nil
end

local function selection_state()
    local workspaceId = object_value(hl.get_active_workspace(), "id")
    local windowAddress = object_value(hl.get_active_window(), "address")
    return tostring(workspaceId) .. ":" .. tostring(windowAddress)
end

local function navigate_to_first_column()
    local previousState
    local maxSteps = #(hl.get_windows() or {}) + #(hl.get_workspaces() or {}) + 1

    for _ = 1, maxSteps do
        local currentState = selection_state()
        if currentState == previousState then
            return
        end

        previousState = currentState
        hl.plugin.scrolloverview.navigate("left")
    end
end

local function navigate_next_column()
    local previousState = selection_state()
    hl.plugin.scrolloverview.navigate("right")

    if selection_state() == previousState then
        navigate_to_first_column()
    end
end

function M.next()
    hl.config({
        plugin = {
            scrolloverview = {
                layout = "horizontal",
                scale = 0.3,
            },
        },
    })
    hl.plugin.scrolloverview.overview("on")
    openedByAltTab = true
    navigate_next_column()
end

function M.close()
    if openedByAltTab then
        hl.plugin.scrolloverview.overview("off")
        openedByAltTab = false
    end
end

return M
```

Load the module and add the keybinds to `~/.config/hypr/hyprland.lua`:

```lua
local altTab = require("scripts.alttab")

hl.bind("ALT + Tab", altTab.next, { submap_universal = true })
hl.bind("ALT + Alt_L", altTab.close, { release = true, transparent = true })
hl.bind("ALT + Alt_R", altTab.close, { release = true, transparent = true })
```

[Back to Advanced configuration](Advanced-configuration.md)
