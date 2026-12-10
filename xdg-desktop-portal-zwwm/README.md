# xdg-desktop-portal-zwwm

Portal backend for zwwm: Screenshot, ScreenCast, Access, FileChooser and
Settings. GTK handles the rest.

zwwm spawns it directly (no D-Bus activation) and authenticates it through an
inherited socket; capture rights end when the process or connection goes away.

Its dialogs are drawn with [vw](https://github.com/binarylinuxx/vw), through the
widgets in `zwwm-ui/`, on the same event loop as D-Bus (sd-bus) and capture.

With [blxshell](https://github.com/binarylinuxx/blxshell)'s generated Matugen
scheme (`~/.local/state/blxshell/matugen-colours.json`) the dialogs take its
colours, in the mode and utility font set in `~/.config/blxshell/config.json`,
and follow it live when the wallpaper or mode changes. Without it they keep a
built-in dark palette.

## Screenshot

- Interactive requests freeze every output and show the selection overlay:
  drag a region, click a window or click a screen, then share it or save it
- Non-interactive requests capture the first output
- PickColor uses the same overlay to pick a pixel
- PNG, BMP, TGA, JPEG and PPM output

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
hidden files, filters (globs, and common MIME types by extension) and choices.

## Settings

`org.freedesktop.appearance`: `color-scheme` follows blxshell's mode (dark
without blxshell), and `accent-color` is its primary colour while its scheme
exists. Changes are announced with `SettingChanged`.

## Dependencies

vw, sd-bus (`libsystemd`, or `basu`), `libzwayland-client`, PipeWire, libdrm
and GBM. Images are written with the vendored `stb_image_write.h` (see
`zwwm-ui/vendor/README.md`).
