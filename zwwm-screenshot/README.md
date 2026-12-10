# zwwm-screenshot

Screenshots for zwwm, drawn with [vw](https://github.com/binarylinuxx/vw).

```sh
zwwm-screenshot            # drag a region; a click takes the window under it
zwwm-screenshot window     # click a window
zwwm-screenshot screen     # click a screen
zwwm-screenshot output     # the first output (or --output NAME) at once
zwwm-screenshot pick       # pick a colour: prints and copies #rrggbb
```

The screen is frozen while you choose. On a 10-bit output (`bit-depth = 10`)
the capture keeps all ten bits and is saved as a 16-bit PNG. Captures go to
`$XDG_PICTURES_DIR/Screenshots` and onto the clipboard as `image/png`;
`-o PATH` saves elsewhere (`-o -` writes to stdout), `--no-save` and
`--no-copy` skip either, `--cursor` includes the pointer and `--delay SEC`
waits first. In the overlay, `r`, `w` and `s` switch modes and Escape cancels.

The overlay uses blxshell's generated colours and font when they exist, like
the portal.

Window captures need zwwm's capture token, which vw presents on its own; they
contain only the window, without borders or effects. The clipboard is held
through wlr-data-control by a background copy of the program until another
client takes the selection.

Bind it in the config:

```zw
bind = , Print, exec, "zwwm-screenshot"
bind = Shift, Print, exec, "zwwm-screenshot output"
```
