The flake exports a NixOS module, packages and an overlay. The module builds zwwm against your system's nixpkgs, so its glibc matches the system Mesa.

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

Bindings can be a list of four-element lists:

```nix
programs.zwwm = {
  enable = true;
  settings = {
    layout = { default = "master-stack"; inner-gap = 8; };
    bind = [
      [ "Mod4" "Return" "exec" "zterm" ]
      [ "Mod4" "Q" "killactive" "" ]
    ];
  };
  zterm = {
    enable = true;
    settings.font = { mono = "JetBrainsMono Nerd Font Mono"; size = 14; };
  };
};
```

A config in your home directory comes before the system one. See [where zwwm looks for its config](../../CONFIG.md#configuration-file).

## Run it without installing

```sh
nix run github:zwwmWM/zwwm
nix run github:zwwmWM/zwwm#zterm
```

## Flake outputs

| Output | Contents |
|---|---|
| `packages.<system>` | `zwwm` (default), `zwwm-no-xwayland`, `zterm`, `libzterm`, `zw-lang`, `zwayland`, `zwayland-scanner`, `zwwm-protocols`, `zwwm-vlk`, `vw` |
| `apps.<system>` | `zterm`, `zwayland-scanner` |
| `nixosModules` | `default`, also exported as `zwwm` |
| `overlays.default` | The libraries, `zwayland-scanner` and `zterm` |
| `devShells.<system>` | Tools and libraries for building zwwm |
| `lib.mkZwwm` | Builds zwwm against the nixpkgs you pass in |
