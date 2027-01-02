The flake exports a NixOS module, a Home Manager module, packages and an overlay. The modules build zwwm against your system's nixpkgs, so its glibc matches the system Mesa.

## Module

```nix
{
  inputs.zwwm.url = "github:zwwmWM/zwwm";

  outputs = { nixpkgs, zwwm, ... }: {
    nixosConfigurations.host = nixpkgs.lib.nixosSystem {
      modules = [
        zwwm.nixosModules.default
        { programs.zwwm.enable = true; }
      ];
    };
  };
}
```

Enabling it installs zwwm, adds the session to your display manager, turns on graphics support and sets up the zwwm and GTK portals.

## Options

| Option | Default | Meaning |
|---|---|---|
| `programs.zwwm.enable` | `false` | Turn zwwm on |
| `programs.zwwm.package` | `null` | Package to install. `null` builds the flake's zwwm against your nixpkgs |
| `programs.zwwm.xwayland.enable` | `true` | Build with Xwayland support and enable Xwayland |
| `programs.zwwm.settings` | `{ }` | Settings as Nix attributes, written to `/etc/xdg/zwwm/config.zw` |
| `programs.zwwm.extraConfig` | `""` | Raw `.zw` text added after `settings` |
| `programs.zwwm.zterm.enable` | `false` | Install zterm |
| `programs.zwwm.zterm.package` | `null` | zterm package. `null` builds the flake's zterm |
| `programs.zwwm.zterm.settings` | `{ }` | Settings written to `/etc/xdg/zterm/config.zw` |
| `programs.zwwm.zterm.extraConfig` | `""` | Raw `.zw` text added after them |

## Settings as Nix

Both modules take the same `settings`. `bind`, `rule` and `layer-rule` are lists, and a binding can have a fifth element with its [flags](../../CONFIG.md#bindings):

```nix
programs.zwwm = {
  enable = true;
  settings = {
    layout = { default = "master-stack"; inner-gap = 8; };
    bind = [
      [ "Mod4" "Return" "exec" "zterm" ]
      [ "Mod4" "Q" "killactive" "" ]
      [ "" "XF86AudioMute" "exec" "wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle" "locked" ]
    ];
    rule = [
      { match.app-id = "mpv"; set = { floating = true; size = "60%x60%"; }; }
    ];
    animations = {
      enabled = true;
      curves.smooth = { type = "bezier"; x1 = 0.22; y1 = 0; x2 = 0.3; y2 = 1; };
      curve = "smooth";
    };
  };
  zterm = {
    enable = true;
    settings.font = { mono = "JetBrainsMono Nerd Font Mono"; size = 14; };
  };
};
```

- Decimals have at most three places.
- `$NAME` in a string expands zw and environment variables. Write `\\$` in Nix for a literal dollar sign.
- A Nix path such as `./glass.frag` is copied to the Nix store.
- `import` always comes first in the file, so your settings override what it brings in.

The NixOS module writes the system config, which only applies when you have no `~/.config/zwwm/config.zw`. zwwm creates that file on its first start, so use the Home Manager module for your own settings. See [where zwwm looks for its config](../../CONFIG.md#configuration-file).

## Home Manager

`homeModules.default` writes `~/.config/zwwm/config.zw` and `~/.config/zterm/config.zw`. A running zwwm reloads its config when you switch.

```nix
{
  imports = [ inputs.zwwm.homeModules.default ];

  programs.zwwm = {
    enable = true;
    settings = {
      layout = { default = "focus-fibonacci"; inner-gap = 10; };
      keyboard.layout = "us,de";
      bind = [ [ "Mod4" "Return" "exec" "zterm" ] ];
    };
    zterm = {
      enable = true;
      settings.font.size = 14;
    };
  };
}
```

On NixOS keep `nixosModules.default` enabled too: it adds the login session, portals and graphics support, which Home Manager cannot.

| Option | Default | Meaning |
|---|---|---|
| `programs.zwwm.enable` | `false` | Install and configure zwwm |
| `programs.zwwm.package` | The flake's zwwm | Package to install and check the config with. `null` does neither |
| `programs.zwwm.settings` | `{ }` | Settings as Nix attributes |
| `programs.zwwm.extraConfig` | `""` | Raw `.zw` text added after `settings` |
| `programs.zwwm.checkConfig` | `true` | Fail the build when `zwwm --check-config` rejects the config |
| `programs.zwwm.zterm.enable` | `false` | Install and configure zterm |
| `programs.zwwm.zterm.package` | The flake's zterm | zterm package. `null` installs nothing |
| `programs.zwwm.zterm.settings` | `{ }` | zterm settings as Nix attributes |
| `programs.zwwm.zterm.extraConfig` | `""` | Raw `.zw` text added after them |

To keep an existing config, move it next to your Nix files and read it in:

```nix
programs.zwwm.extraConfig = builtins.readFile ./config.zw;
```

- Home Manager won't replace a config it didn't write. Move the old file away first, or set `home-manager.backupFileExtension`.
- The generated file is read-only. Change it through Nix.
- Relative shader paths still start in `~/.config/zwwm`.
- Relative imports start in the Nix store. Use a Nix path or `"$HOME/..."` instead, and set `checkConfig = false` for files outside the store.
- The check doesn't compile shaders or look for their files.

## Run it without installing

```sh
nix run github:zwwmWM/zwwm
nix run github:zwwmWM/zwwm#zterm
```

## Flake outputs

| Output | Contents |
|---|---|
| `packages.<system>` | `zwwm` (default), `zwwm-no-xwayland`, `zterm`, `libzterm`, `zw-lang`, `zwayland`, `zwayland-scanner`, `zwwm-protocols`, `zwwm-vlk`, `zwwm-renderer`, `vw` |
| `apps.<system>` | `zterm`, `zwayland-scanner` |
| `nixosModules` | `default`, also exported as `zwwm` |
| `homeModules` | `default`, also exported as `zwwm` |
| `overlays.default` | The libraries, `zwayland-scanner` and `zterm` |
| `devShells.<system>` | Tools and libraries for building zwwm |
| `lib.mkZwwm` | Builds zwwm against the nixpkgs you pass in |
