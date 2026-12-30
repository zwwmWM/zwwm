zwwm has colour management built into its own protocol, `zwwm-hdr-v1`. An app names the encoding of its pixels in one request, and zwwm converts them for whichever monitor the window is on. SDR and HDR windows can share a screen.

An app that sets nothing is treated as sRGB.

## Shortcuts

Common formats are one `set_encoding` call. There's no image description to build and no reply to wait for.

| Content | Transfer | Primaries |
|---|---|---|
| HDR10 | `pq` | `bt2020` |
| HLG broadcast | `hlg` | `bt2020` |
| scRGB from Windows games or Vulkan | `scrgb` | `bt709` |
| Display P3 | `srgb` | `display_p3` |
| Adobe RGB | `gamma22` | `adobe_rgb` |
| SDR video | `bt1886` | `bt709` |
| ACES2065-1 | `linear` | `aces_ap0` |
| ACEScg | `linear` | `aces_ap1` |
| ACEScc | `acescc` | `aces_ap1` |
| ACEScct | `acescct` | `aces_ap1` |

Each transfer also sets sensible brightness defaults:

| Transfer | White (nits) | Peak (nits) |
|---|---:|---:|
| `pq` | 203 | 10000 |
| `hlg` | 203 | 1000 |
| `scrgb` | 203 | 80 |
| `bt1886` | 100 | 100 |
| All others | 80 | 80 |

For scRGB, the peak is the level of the value 1.0. Brighter content uses values above it.

## Example

This marks a surface as HDR10. The code uses the C header that `wayland-scanner` generates from `share/zwwm/protocols/zwwm-hdr-v1.xml`.

```c
struct zwwm_hdr_surface_v1 *hdr =
    zwwm_hdr_manager_v1_get_surface(manager, surface);

zwwm_hdr_surface_v1_set_encoding(hdr,
    ZWWM_HDR_MANAGER_V1_TRANSFER_PQ,
    ZWWM_HDR_MANAGER_V1_PRIMARIES_BT2020, 0);

wl_surface_commit(surface);
```

The change takes effect with the next commit. `reset` returns the surface to sRGB.

## Skip the conversion

zwwm sends a `preferred` event with the encoding that suits the window's monitor, and again when the window moves or the monitor changes. Content already in that encoding needs no conversion.

| Monitor | Preferred encoding |
|---|---|
| HDR | `pq` with `bt2020`, at the monitor's `sdr-white` and peak |
| SDR | `srgb` with `bt709` |

A fullscreen app that matches can go straight to the display. See [HDR](../../CONFIG.md#hdr) for when that happens.

## ACES views

`set_view` renders scene light for the display, the way the ACES views in Blender do.

| View | Result |
|---|---|
| `none` | Decoded values are shown as they are |
| `aces_1_3` | ACES 1.3 for a 100-nit sRGB display, shown at `sdr-white` |
| `aces_2_0` | ACES 2.0 for the monitor's peak in HDR, or for 100 nits in SDR |

With an ACES view, the brightness values of the encoding are ignored.

## Fine control

| Request | Use it for |
|---|---|
| `set_luminance` | A different reference white or peak. Peak is ignored for `pq` |
| `set_primaries` | Primaries without a name, as CIE xy coordinates |
| `set_encoding` with `gamma` | Any power curve from 1.0 to 10.0 |
| `set_mastering`, `set_content_light` | HDR10 metadata. These are hints and don't change the picture yet |

`set_encoding` also accepts the `linear` and `gamma28` transfers, and the `dci_p3`, `pal`, `pal_m`, `ntsc` and `generic_film` primaries. ICC profiles aren't part of the protocol.

## Ask about the monitor

`get_output` reports whether HDR is on, the SDR white, the peak and the minimum brightness, and sends them again when they change. Version 2 adds what the display, driver and GPU support, and the reason HDR is unavailable.

## Standard protocol

zwwm 1.3.1 doesn't offer `wp_color_manager_v1`, so apps that only speak that protocol are shown as sRGB.
