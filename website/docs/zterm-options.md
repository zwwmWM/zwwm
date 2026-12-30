## Command line

Command-line options win over the config file.

| Option | Effect |
|---|---|
| `daemon` | Keep fonts and GPU resources ready for faster windows |
| `--config FILE`, `--no-config` | Use another config, or none |
| `--standalone` | Run on compositors other than zwwm |
| `--theme NAME`, `--list-themes` | Choose or list themes |
| `--font FAMILY`, `--font-size PIXELS`, `--font-weight WEIGHT` | Main font |
| `--font-mono`, `--font-bold`, `--font-italic`, `--font-bold-italic`, `--font-symbols`, `--font-emoji` | Font for each role |
| `--text-rounding 0..1`, `--icon-scale 0.5..3` | Glyph shape and icon size |
| `--background-opacity 0..1` | Background opacity |
| `--cursor beam`, `line` or `block` | Cursor shape |
| `--cursor-blink`, `--no-cursor-blink` | Cursor blinking |
| `--padding`, `--padding-x`, `--padding-y` | Space around the text |
| `--shell PROGRAM` | Shell to start |
| `-e COMMAND [ARGS]` | Run a program instead of the shell |

## More settings

These are the defaults for settings not shown above:

<!-- config-check: skip -->
```zw
rendering = {
  text-rounding-per-mille = 200
  icon-scale-per-mille = 1300
}

shell = []
input = {
  mouse-reporting = true
  alternate-scroll = true
  scroll-lines = 3
  touchpad-scroll-per-mille = 1000
}
scrollback-lines = 10000
standalone = false
window = { width = 960 height = 600 padding-x = 10 padding-y = 10 }
```

An empty `shell` starts your login shell. The cursor shape `line` is an underline.
