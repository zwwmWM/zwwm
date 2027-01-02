{
  description = "zwwm: an event-driven C++ Wayland compositor";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
  # The portal and zwwm-screenshot draw their UI with vw.
  inputs.vw = {
    url = "github:binarylinuxx/vw";
    inputs.nixpkgs.follows = "nixpkgs";
  };

  outputs = { self, nixpkgs, vw }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs systems;
      # vw compiles zwayland in; build it from this tree so both sides share the wire code.
      zwaylandSource = nixpkgs.lib.fileset.toSource {
        root = ./.;
        fileset = nixpkgs.lib.fileset.unions [ ./zwayland-scanner ./zwayland ./zwwm-protocols ];
      };
      vwFor = system: vw.packages.${system}.vw.override { zwwm = zwaylandSource; };
      # pkgs must already carry overlays.default.
      mkZwwm = pkgs: { xwayland ? true }:
        pkgs.callPackage ./nix/package.nix {
          inherit self;
          stdenv = pkgs.clangStdenv;
          xwaylandSupport = xwayland;
          vw = vwFor pkgs.stdenv.hostPlatform.system;
        };
    in {
      # Builds zwwm against a caller's nixpkgs, so its glibc matches the system Mesa.
      lib.mkZwwm = pkgs: mkZwwm (pkgs.extend self.overlays.default);

      overlays.default = final: prev: {
        zwayland-scanner = final.callPackage ./nix/zwayland-scanner.nix {
          stdenv = final.clangStdenv;
        };
        zwwm-protocols = final.callPackage ./nix/zwwm-protocols.nix { };
        zwayland = final.callPackage ./nix/zwayland.nix {
          stdenv = final.clangStdenv;
        };
        zwwm-vlk = final.callPackage ./nix/zwwm-vlk.nix {
          stdenv = final.clangStdenv;
        };
        zwwm-renderer = final.callPackage ./nix/zwwm-renderer.nix {
          stdenv = final.clangStdenv;
        };
        zterm = final.callPackage ./nix/zterm.nix {
          stdenv = final.clangStdenv;
        };
        libzterm = final.callPackage ./nix/libzterm.nix {
          stdenv = final.clangStdenv;
        };
        zw-lang = final.callPackage ./nix/zw-lang.nix {
          stdenv = final.clangStdenv;
        };
      };

      packages = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system}.extend self.overlays.default;
        in {
          inherit (pkgs) zwayland zwayland-scanner zwwm-protocols zwwm-vlk zwwm-renderer zterm libzterm zw-lang;
          vw = vwFor system;
          default = mkZwwm pkgs { };
          zwwm = mkZwwm pkgs { };
          zwwm-no-xwayland = mkZwwm pkgs { xwayland = false; };
        });

      apps = forAllSystems (system: {
        zterm = {
          type = "app";
          program = "${self.packages.${system}.zterm}/bin/zterm";
        };
        zwayland-scanner = {
          type = "app";
          program = "${self.packages.${system}.zwayland-scanner}/bin/zwayland-scanner";
        };
      });

      nixosModules.default = import ./nix/module.nix { inherit self; };
      nixosModules.zwwm = self.nixosModules.default;

      homeModules.default = import ./nix/home-module.nix { inherit self; };
      homeModules.zwwm = self.homeModules.default;

      devShells = forAllSystems (system:
        let
          pkgs = nixpkgs.legacyPackages.${system};
        in {
          default = pkgs.mkShell {
            packages = with pkgs; [
              cmake
              meson
              ninja
              pkg-config
              clang
              dbus
              dbus.dev
              libffi
              fontconfig
              freetype
              vulkan-headers
              vulkan-loader
              vulkan-tools
              vulkan-validation-layers
              glslang
              spirv-tools
              pango
              harfbuzz
              libdrm
              libgbm
              libinput
              libpng
              libxkbcommon
              libX11
              libXcursor
              xorgproto
              wayland
              libxcb
              libXau
              libXdmcp
              pipewire
              pipewire.dev
              seatd
              shaderc
              systemdLibs
              xdg-desktop-portal
              xdg-desktop-portal-gtk
            ];
            buildInputs = [ (vwFor system) ];
            shellHook = ''
              export CC=clang
              export CXX=clang++
              export XDG_CURRENT_DESKTOP=zwwm
              export XDG_SESSION_DESKTOP=zwwm
              export NIX_XDG_DESKTOP_PORTAL_DIR="$HOME/.local/share/xdg-desktop-portal/portals"
            '';
          };
        });
    };
}
