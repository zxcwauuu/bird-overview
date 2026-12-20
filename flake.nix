{
    description = "A scrollable overview plugin for Hyprland with 2D floors, Alt+Tab switching, and workspace labels";

    inputs = {
        nixpkgs.url = "github:nixos/nixpkgs?ref=nixos-unstable";
        hyprland.url = "github:hyprwm/Hyprland";
        flake-parts = {
            url = "github:hercules-ci/flake-parts";
            inputs.nixpkgs-lib.follows = "nixpkgs";
        };
    };

    outputs = inputs @ {
        self,
        nixpkgs,
        hyprland,
        flake-parts,
        ...
    }:
        flake-parts.lib.mkFlake {inherit inputs;} {
            systems = [
                "x86_64-linux"
                "aarch64-linux"
            ];

            perSystem = {
                config,
                pkgs,
                system,
                ...
            }: let
                hyprlandPackage = hyprland.packages.${system}.hyprland;
            in {
                packages.scrolloverview = pkgs.hyprlandPlugins.mkHyprlandPlugin {
                    hyprland = hyprlandPackage;
                    pluginName = "scrolloverview";
                    version = self.shortRev or self.dirtyShortRev or "unknown";
                    src = ./.;

                    buildInputs = [pkgs.lua5_4 pkgs.librsvg];

                    enableParallelBuilding = true;
                    dontUseCmakeConfigure = true;

                    buildPhase = ''
                        runHook preBuild
                        export SCROLLOVERVIEW_BUILD_VERSION="${self.shortRev or self.dirtyShortRev or "unknown"}"
                        make all
                        runHook postBuild
                    '';

                    installPhase = ''
                        runHook preInstall
                        mkdir -p "$out/lib"
                        mv scrolloverview.so "$out/lib/libscrolloverview.so"
                        runHook postInstall
                    '';

                    meta = {
                        description = "Scrollable workspace overview plugin for Hyprland with 2D floors and Alt+Tab switching";
                        homepage = "https://github.com/zxcwauuu/bird-overview";
                        license = pkgs.lib.licenses.bsd3;
                        platforms = pkgs.lib.platforms.linux;
                    };
                };

                packages.default = config.packages.scrolloverview;

                devShells.default = pkgs.mkShell {
                    name = "hyprland-scroll-overview-dev";

                    inputsFrom = [config.packages.scrolloverview];

                    nativeBuildInputs = with pkgs; [
                        cmake
                        meson
                        clang-tools
                        ninja
                        pkg-config
                    ];
                };
            };
        };
}
