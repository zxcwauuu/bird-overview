> [!NOTE]
> `bird-overview` is a fork of [yayuuu/hyprland-scroll-overview](https://github.com/yayuuu/hyprland-scroll-overview). It keeps the internal plugin name `scrolloverview` for drop-in configuration compatibility.

## Dependencies

Build dependencies (development packages) required for every installation method:

`hyprland` headers, `pkg-config`, `pixman-1`, `libdrm`, `pangocairo`, `librsvg-2.0`, `libinput`, `libudev`, `wayland-server`, `xkbcommon`, `lua5.4` (>= 5.4), a C++23 capable compiler (the same one your Hyprland headers require) and `make`.

`librsvg-2.0` is used to render SVG application icons for [workspace labels](Workspace-labels.md). Typical package names: `librsvg2-devel` (Fedora), `librsvg2-dev` / `librsvg-devel` (Debian, Ubuntu, openSUSE), `librsvg` (Arch, which ships headers in the main package).

The plugin must be built against the same Hyprland version that is running. Rebuild it after every Hyprland update.

## Using Hyprpm (recommended)

1. Install the dependencies listed above. `hyprpm` does not install them for you.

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

5. To load enabled plugins automatically when Hyprland starts, run `hyprpm reload`.

   Lua configuration:

   ```lua
   hl.on("hyprland.start", function()
       hl.exec_cmd("hyprpm reload")
   end)
   ```

   Hyprlang configuration:

   ```ini
   exec-once = hyprpm reload
   ```

6. Configure and enjoy. See [Basic configuration](Basic-configuration.md).

## Building from source

1. Clone the repository and enter its directory:

   ```bash
   git clone https://github.com/zxcwauuu/bird-overview.git
   cd bird-overview
   ```

2. Build the plugin with one of the supported build systems:

   ```bash
   make                                        # produces ./scrolloverview.so
   ```

   ```bash
   cmake -B build && cmake --build build       # produces build/libscrolloverview.so
   ```

   ```bash
   meson setup build && meson compile -C build # produces build/libscrolloverview.so
   ```

3. Load the plugin into the running Hyprland instance:

   ```bash
   hyprctl plugin load "$(pwd)/scrolloverview.so"
   ```

4. To load the plugin automatically when Hyprland starts, add it to your configuration using the absolute path of the built `.so` file.

   Lua configuration:

   ```lua
   local pluginPath = "/absolute/path/to/scrolloverview.so"
   hl.plugin.load(pluginPath)
   ```

   Hyprlang configuration:

   ```ini
   plugin = /absolute/path/to/scrolloverview.so
   ```

To reload after rebuilding: `hyprctl plugin unload <path> && hyprctl plugin load <path>`.

## Nix / NixOS

The repository provides a flake that builds the plugin against the Hyprland package pinned in `flake.lock`:

```bash
nix build .#scrolloverview     # result/lib/libscrolloverview.so
nix develop                    # development shell
```

To use it in a NixOS or Home Manager configuration, add the flake as an input that follows your Hyprland input, so the plugin and the compositor are built from the same source:

```nix
inputs = {
  hyprland.url = "github:hyprwm/Hyprland";
  scrolloverview = {
    url = "github:zxcwauuu/bird-overview";
    inputs.hyprland.follows = "hyprland";
  };
};
```

Then add `inputs.scrolloverview.packages.${pkgs.system}.scrolloverview` to `wayland.windowManager.hyprland.plugins` (Home Manager) and keep the Hyprland version the same as the one in your `flake.lock`. `librsvg` is a build input of the flake; no extra runtime packages are needed. Icons for [workspace labels](Workspace-labels.md) are found through `$XDG_DATA_DIRS`, which NixOS and Home Manager populate with the icon themes of installed applications.
