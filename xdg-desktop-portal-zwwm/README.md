# xdg-desktop-portal-zwwm

Portal backend for zwwm: Screenshot, ScreenCast, Access, FileChooser and
Settings. GTK handles the rest.

zwwm spawns it directly (no D-Bus activation) and authenticates it through an
inherited socket; capture rights end when the process or connection goes away.

Its dialogs are drawn with [vw](https://github.com/binarylinuxx/vw), through the
widgets in `zwwm-ui/`, on the same event loop as D-Bus (sd-bus) and capture.

With [blxshell](https://github.com/binarylinuxx/blxshell)'s generated Matugen
scheme (`~/.local/state/blxshell/matugen-colours.json`) the dialogs take its
colours, with the mode, colour preset (Neutral, AMOLED, Mono), colour overrides
and utility font set in `~/.config/blxshell/config.json`, and follow changes
live. Without it they keep a built-in dark palette.

## Screenshot

- Interactive requests freeze every output and show the selection overlay:
  drag a region, click a window or click a screen, then share it or save it
- Non-interactive requests capture the first output
- PickColor uses the same overlay to pick a pixel
- PNG and PPM (sixteen bits a channel from 10-bit outputs) and BMP output

Public screencopy for tools like `grim` is separate from the portal; see also
`zwwm-screenshot`.

## ScreenCast

One monitor or window per session, BGRx up to 60 fps, DMA-BUF or MemFd.
Window streams contain only the client's surfaces, without borders or effects.
The cursor can be hidden or embedded.

Not implemented: metadata cursor, multiple sources, virtual outputs,
persistence, resize.

## FileChooser

Open, save, save-several and folder dialogs with places, a location field,
search, hidden files, filters and choices.

- Search is fuzzy and covers the current folder and everything below it, best
  matches first. Space-separated words must all match; a word with a `/` is
  matched against the path. It follows the active filter and the hidden files
  setting. Enter opens the selected or first result, Escape clears the search
- Filters go by file contents, so a JPEG without an extension shows up under
  images and a web page named `.png` does not. Extensions decide only when the
  contents are inconclusive, or when shared-mime-info is missing

## Settings

`org.freedesktop.appearance`: `color-scheme` follows blxshell's mode (dark
without blxshell), and `accent-color` is its primary colour while its scheme
exists. Changes are announced with `SettingChanged`.

## Dependencies

vw, sd-bus (`libsystemd`, or `basu`), `libzwayland-client`, PipeWire, libdrm
and GBM. Images are encoded by `zwwm-ui` itself. File type detection reads the
shared-mime-info database at run time.
