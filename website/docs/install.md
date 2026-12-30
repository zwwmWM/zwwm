Packages are attached to each [GitHub release](https://github.com/zwwmWM/zwwm/releases). Arch, Fedora and Void packages are built for x86_64. NixOS builds from the flake.

Every package needs `vw`, the widget library behind the portal and screenshot dialogs. Download it from the same release and install both together.

## Arch Linux

Download `vw-*.pkg.tar.zst` and `zwwm-*.pkg.tar.zst`, then run this in that folder:

```sh
sudo pacman -U vw-*.pkg.tar.zst zwwm-*.pkg.tar.zst
```

Install `xdg-desktop-portal-gtk` too if you want the portals zwwm doesn't provide itself.

## Fedora

Download the `vw` and `zwwm` RPMs. You don't need `vw-devel` to run zwwm. The 1.3.1 packages are built for Fedora 45.

```sh
sudo dnf install ./vw-0*.rpm ./zwwm-*.rpm
```

## Void Linux

The packages are for x86_64 with glibc. xbps installs from a repository, so index the download folder first:

```sh
xbps-rindex -a *.xbps
sudo xbps-install -R . zwwm
```

## NixOS

Use the flake's module. See [NixOS and Nix](nixos.md).

## Other systems

| System | Status |
|---|---|
| Debian 13 | Not supported for now. Its kernel headers, libdrm and PipeWire are too old. |
| FreeBSD | Experimental and not yet tested on real hardware. See [building for FreeBSD](build.md#freebsd). |
| Anything else | [Build from source](build.md). |

## Check the install

```sh
zwwm --version
zwwm --check-config ~/.config/zwwm/config.zw
```

A release prints its version number. A build from a git checkout that isn't on the release tag prints `git-rolling-<commit>`.
