Defining a `scrolloverview` submap replaces the built-in arrow/Return/Escape keyboard navigation in the overview and gives you full control over its keybinds. The submap is activated automatically when the overview opens, and closing the overview restores the previous submap. This makes custom interactions possible, such as closing the window under the mouse cursor with a middle click.

> [!TIP]
> Built-in [Alt+Tab hold mode](ALT-Tab-overview.md) still detects release of the auto-detected hold modifier (`Alt`, `Super`, or `Ctrl`) while a submap is active; keep your `alttab`, `alttab_prev`, `alttab_floor`, and `alttab_floor_prev` binds reachable inside the submap (`bindu` in Hyprlang or `{ submap_universal = true }` in Lua) so subsequent presses continue cycling while open.

To use a different submap name, set the `submap_name` option (see [Basic configuration](Basic-configuration.md)). The examples below use the default name, `scrolloverview`.

While a submap is active, regular Hyprland keybinds defined outside it are not handled unless marked universal (`{ submap_universal = true }` in Lua) or repeated inside the submap in Hyprlang.

Mouse wheel actions can also be bound inside the submap. If a scroll action is not bound, ScrollOverview continues to use its built-in behavior for that action. Defining a matching scroll bind overrides the built-in action while the submap is active.

### Hyprlang

```ini
# ~/.config/hypr/hyprland.conf
submap = scrolloverview
bind = , left, scrolloverview:navigate, left
bind = , right, scrolloverview:navigate, right
bind = , up, scrolloverview:navigate, up
bind = , down, scrolloverview:navigate, down
bind = , Return, scrolloverview:overview, select
bind = , Escape, scrolloverview:overview, off
bind = , mouse:274, scrolloverview:window, close
# Optional for native drag adoption when cross_monitor_drag = true:
bindm = SUPER, mouse:272, movewindow
submap = reset
```

### Lua

```lua
-- ~/.config/hypr/hyprland.lua
hl.define_submap("scrolloverview", function()
    hl.bind("left",   hl.plugin.scrolloverview.navigate("left"))
    hl.bind("right",  hl.plugin.scrolloverview.navigate("right"))
    hl.bind("up",     hl.plugin.scrolloverview.navigate("up"))
    hl.bind("down",   hl.plugin.scrolloverview.navigate("down"))
    hl.bind("return", hl.plugin.scrolloverview.overview("select"))
    hl.bind("escape", hl.plugin.scrolloverview.overview("off"))
    hl.bind("mouse:272", function()
        -- Select the clicked window, or just the workspace if no window was clicked, then close the overview. This is the default behaviour if submap is not defined.
        hl.plugin.scrolloverview.overview("select")
        hl.plugin.scrolloverview.window("select")
        hl.plugin.scrolloverview.overview("off")
    end, { mouse = true })
    hl.bind("mouse:274", hl.plugin.scrolloverview.window("close"), { mouse = true })
end)

-- Example Hyprland bind that keeps working inside the submap:
for i = 1, 10 do
    local key = tostring(i % 10)
    hl.bind("ALT + " .. key, function()
        hl.plugin.scrolloverview.workspace(tostring(i))
    end, { submap_universal = true })
end
```

For native drag adoption with `cross_monitor_drag = true` in Lua, add this optional submap bind:

```lua
hl.bind("SUPER + mouse:272", hl.dsp.window.drag(), { mouse = true })
```

[Back to Configuration](Configuration.md)
