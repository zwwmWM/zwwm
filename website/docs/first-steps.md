On the first start zwwm copies its default config to `~/.config/zwwm/config.zw`, with the shaders beside it. Changes apply as soon as you save.

## Before you start

The default config opens `ghostty` as the terminal and `fuzzel` as the launcher. Install them, or change these two lines at the top of the file:

```zw
TERMINAL = "ghostty"
LAUNCHER = "fuzzel"
```

zwwm doesn't include a panel. [Just Enough Shell](https://github.com/ORFLEM/just_enough_shell) and [blxshell](https://github.com/binarylinuxx/dots) support it natively.

## Default keys

| Keys | Action |
|---|---|
| Super+Enter | Open the terminal |
| Super+D | Open the launcher |
| Super+Q | Close the window |
| Super+F | Switch between floating and tiled |
| Super+M | Fullscreen |
| Super+Tab | Focus the next window |
| Super+arrows | Focus the nearest window in that direction |
| Super+1 to 9 | Go to a tag |
| Super+Shift+1 to 9 | Move the window to a tag |
| Super+R | Reload the config |
| Super+Shift+Escape | Exit zwwm |
| Ctrl+Alt+F1 to F12 | Switch to another TTY |

These work in the endless canvas layout:

| Input | Action |
|---|---|
| Super+scroll | Zoom |
| Super+middle-drag | Pan |
| Left-drag on the background | Pan |
| Super+left-drag | Move a window |
| Super+right-drag | Resize a window |
| Super+G, then left-drag | Move a window together with its neighbours |

## Things you'll probably want

Screenshots have no default key. This adds two:

```zw
bind = , Print, exec, "zwwm-screenshot"
bind = Shift, Print, exec, "zwwm-screenshot output"
```

Start programs with the session:

```zw
exec-sh-on-startup = ["waybar", "swww-daemon"]
```

Show the overview, which has no default key either:

```sh
zwwmctl dispatch overview ""
```

Change the keyboard layout:

```zw
keyboard = {
  layout = "us,de"
  options = "grp:alt_shift_toggle"
}
```
