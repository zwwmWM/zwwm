# zwwm Configuration Guide

zwwm uses `.zw` configuration files. The format supports variables, imports,
objects, arrays, repeated assignments, comments, and live reload.

> [!WARNING]
> Configuration is unstable while zwwm is under active development. Names,
> ranges, defaults, and behavior may change without backward compatibility.

## Configuration File

zwwm loads the first applicable configuration in this order:

1. The path in `ZWWM_CONFIG`, when the variable is set.
2. `$XDG_CONFIG_HOME/zwwm/config.zw`.
3. `$HOME/.config/zwwm/config.zw` when `XDG_CONFIG_HOME` is unset.
4. `/etc/xdg/zwwm/config.zw`.

The installed reference configuration is `zwwm/data/config.zw` in the source
tree and `/etc/xdg/zwwm/config.zw` after a system installation.

The active file is watched for changes. A successful edit is applied live. A
failed reload keeps the previous valid configuration and displays an error
popup on every monitor until the error is fixed. The popup is drawn by
`zwwm-notify` as a layer surface with the namespace `zwwm-notify`. An invalid
startup file uses built-in defaults and remains watched so it can recover after
the file is fixed.

## Language Basics

Custom interpreters may use `zwwm-window-manager-v1` to apply typed runtime
configuration transactions without parsing or generating `config.zw`.
The protocol controls bindings, rules, input, keyboard, animations, output
scale/transform, and shaders. Layout algorithms and placement are separate.
See [the protocol guide](zwwm-protocols/README.md#configuration).
Version 2 also supports external window policy ownership and `external` bindings;
`zwwm-layout-manager-v1` provides independent placement ownership. See
[writing an external window manager](zwwm-protocols/README.md#external-window-managers).

Comments begin with `--`:

```zw
-- This is a comment.
layout = {
  inner-gap = 12 -- Inline comments are allowed.
}
```

Values include strings, booleans, integers, `null`, arrays, lists, objects, and
variable references:

```zw
NAME = "value"
enabled = true
count = 3
items = ["one", "two"]
object = { name = "example" enabled = true }
```

Uppercase assignments define string variables. Reference them with `$NAME`:

```zw
TERMINAL = "ghostty"
MOD = "Mod4"

bind = $MOD, Return, exec, $TERMINAL
environment = { TERMINAL = $TERMINAL }
```

Variables must be defined somewhere in the merged configuration. Variables are
supported where a setting accepts a resolved string, such as bindings and
environment values.

## Imports

`import` accepts one path or an array:

<!-- config-check: skip -->
```zw
import = "appearance.zw"
import = ["bindings.zw", "$HOME/.config/zwwm/outputs.zw"]
```

Relative paths are resolved beside the importing file. Import paths expand
process environment variables written as `$VAR` or `${VAR}`. Imports are
recursive, and cycles are errors.

Imported assignments are inserted where the `import` appears. For singleton
settings such as `shaders`, `input`, or `output`, the last assignment wins.
Repeated `bind`, `rule`, and `layer-rule` assignments accumulate in declaration
order.

<!-- config-check: skip -->
```zw
import = "defaults.zw"

-- Replaces the complete input object selected from defaults.zw.
input = {
  focus-mode = "hover"
  reverse-mouse-scrolling = true
}
```

Singleton objects are not merged field by field. Include every non-default field
you want in the final object.

## Bindings

A binding contains four comma-separated values and an optional fifth one of
flags:

<!-- config-check: skip -->
```zw
bind = MODIFIERS, KEY, ACTION, ARGUMENT
bind = MODIFIERS, KEY, ACTION, ARGUMENT, FLAGS
```

FLAGS is a comma-joined list. Pick at most one trigger: `press` (default),
`release`, `tap` (released before `mobile.hold-ms`), `hold` (held for
`mobile.hold-ms`, fires once) or `repeat` (fires on press, then at the keyboard
repeat rate). Add `locked` to also fire while the session is locked. A key can
carry both a `tap` and a `hold` bind:

```zw
bind = , XF86PowerOff, exec, "wlopm --toggle '*'", "tap,locked"
bind = , XF86PowerOff, exec, "$HOME/.local/bin/power-menu", "hold,locked"
bind = , XF86AudioRaiseVolume, exec, "wpctl set-volume @DEFAULT_SINK@ 5%+", "repeat,locked"
```

Modifiers are XKB modifier names joined with `+`. Omit the first value or use an
empty string when no modifier is required. Keyboard keys use XKB keysym names.
`scrollback` and `scrollforward` match vertical mouse-wheel movement.
Mouse buttons use `left`, `right`, `middle`, `back`, `forward` as the key name.
Quote values when needed.

```zw
MOD = "Mod4"

bind = $MOD, Return, exec, "ghostty"
bind = "Mod4+Shift", Escape, exit, ""
bind = $MOD, scrollback, zoomin, ""
bind = $MOD, scrollforward, zoomout, ""
bind = $MOD, Left, focus, "left"
bind = $MOD, G, movecluster, ""
bind = $MOD, period, focusoutput, "next"
bind = "Mod4+Shift", period, movetooutput, "next"
bind = , Home, exec, "jes-cli screenpicker"
bind = , Print, exec, "zwwm-screenshot"
bind = Shift, Print, exec, "zwwm-screenshot output"
bind = Mod4, middle, pan, ""
bind = , right, leftclick, "echo right clicked"
bind = , left, rightclick, "echo left clicked"
```

| Action | Argument | Behavior |
|---|---|---|
| `exec` | Shell command | Runs `sh -c ARGUMENT`, resolving `sh` through `PATH`. |
| `reload` | Ignored | Reloads the active configuration. |
| `exit` | Ignored | Exits zwwm. |
| `focus` | Empty or `"left"`, `"right"`, `"up"`, `"down"` | Empty cycles focus. A direction selects the nearest visible window on the same output and centers the canvas camera on it. Click and Tab focus do not recenter. |
| `focusoutput` | `"left"`, `"right"`, `"up"`, `"down"`, `"next"`, `"previous"` or a connector name | Moves the pointer to the center of that monitor and focuses its newest visible window. `next` and `previous` follow connector-name order and wrap around. |
| `movetooutput` | Same as `focusoutput` | Moves the focused window to that monitor's active tag, keeping its floating position relative to the monitor, and follows it. |
| `movecluster` | Empty | Arm the focused canvas window and its connected nearby windows; left-drag moves the group together. Press again before dragging to cancel. |
| `killactive` | Ignored | Requests that the focused window close. |
| `killsession` | Ignored | Terminates the compositor session, currently equivalent to `exit`. |
| `togglefloating` | Ignored | Toggles the focused window between tiled and floating. |
| `toggle-fullscreen` | Ignored | Toggles fullscreen only on the focused window. `fullscreen` remains an alias. |
| `tag` | `"1"` through `"9"` | Switches to a tag. |
| `movetotag` | `"1"` through `"9"` | Moves the focused window to a tag. |
| `zoomin` | Ignored | Zooms the active endless-canvas viewport in around the pointer. |
| `zoomout` | Ignored | Zooms the active endless-canvas viewport out around the pointer. |
| `pan` | Ignored | Starts interactive canvas panning on the active output (endless-canvas layout). Rebind the default Super+left-drag on background. |
| `leftclick` | Shell command | Runs `sh -c ARGUMENT` on left-button press. |
| `rightclick` | Shell command | Runs `sh -c ARGUMENT` on right-button press. |
| `middleclick` | Shell command | Runs `sh -c ARGUMENT` on middle-button press. |

Use `""` for actions that do not need an argument.

## User Shaders

When `shaders` is omitted, zwwm loads its packaged default shaders, with a
checkout-asset fallback for development builds. Explicit relative shader
sources resolve beside the entry-point configuration file.

`shaders` is a registry of named Vulkan GLSL 4.50 fragment shaders, compiled
to SPIR-V when shaders load (see [Shader ABI](#shader-abi)). Every entry has
a `role`, a source path, and optional reflected values. At least one `window` and
`border` shader is required; `background` and `shadow` are optional. The first shader declared for a
role is its default.

```zw
shaders = {
  blur = {
    role = "window"
    source = "shaders/window.frag"
    values = {
      radius = 10
      blur_radius = 8
      blur_passes = 3
      blur_brightness = 100
      blur_contrast = 100
      blur_saturation = 100
      blur_noise = 0
    }
  }
  border = {
    role = "border"
    source = "shaders/border.frag"
    values = {
      width = 3
      radius = 10
      gradient_colors = ["#2e3744", "#1f2731", "#2e3744"]
      focused_gradient_colors = ["#75c5ff", "#3da6f2", "#2474ae"]
    }
  }
  background = {
    role = "background"
    source = "shaders/background.frag"
  }
}
```

`shaders/kawase-glass.frag` (installed next to the defaults) is a liquid-glass
window shader over the dual-Kawase backdrop:

```zw
kawase_glass = {
  role = "window"
  source = "shaders/kawase-glass.frag"
  values = {
    radius = 10
    rounding_power = 2
    blur_radius = 2
    blur_passes = 4
    rim_width = 24            -- lens width in px
    refraction = 16           -- bend in px at the edge
    chromatic_centi_px = 150  -- colour fringe in hundredths of a px
    tint_per_mille = 1000
    client_opacity = 100      -- keep equal to the window rule's opacity
  }
}
```

Window shaders draw popups without backdrop.

Relative paths are resolved beside the active `config.zw`. When neither
`ZWWM_CONFIG` nor a user config exists, zwwm creates
`$XDG_CONFIG_HOME/zwwm/config.zw` (or `$HOME/.config/zwwm/config.zw`) and copies
the three editable default shaders beside it. Existing files are never
overwritten. An explicit `ZWWM_CONFIG` path is never created automatically.

Shader files are read at startup, after a successful configuration reload, and
by this explicit transaction (required when only a `.frag` file changes):

```sh
zwwmctl rebuild-switch-shaders
```

Every registered shader is compiled and linked for every active GPU
before any program is switched. If reading, compiling, or validating any shader
fails, all contexts keep the previous programs and the command reports the
diagnostic. Shader files are trusted GPU code; malformed source is recoverable,
but a GPU-hanging shader cannot be sandboxed by the compositor.

### Shader Values

Values are written once, when shaders load, into the shader's config block:
a uniform block at `layout(set = 1, binding = 0, std140)`. A value named `NAME`
fills the block member `NAME`:

| Configuration value | Block member |
|---|---|
| Boolean | `bool` |
| Integer | `int`, `uint`, or `float` |
| `#RRGGBB` or `#RRGGBBAA` | `vec4` with normalized components |
| Two to four integers | `ivec2..4` or `vec2..4` |
| One to twenty colors | `vec4 NAME[N]`; an `int NAME_count` member receives the active count |

```glsl
layout(set = 1, binding = 0, std140) uniform Config {
  int width;
  vec4 gradient_colors[20];
  int gradient_colors_count;
} config;
```

Uppercase string variables may provide numeric shader values. For example,
`RADIUS = "20"` and `radius = $RADIUS` produce an integer value.

Some names also configure the compositor pipeline:

| Role | Value | Meaning |
|---|---|---|
| `border` | `width` | Border geometry width. |
| `border` | `radius` | Window corner radius before canvas and animation scaling. |
| `window` | `blur_radius` | Prepared backdrop blur radius, `0..64`. |
| `window` | `blur_passes` | Blur pass count, clamped to `1..8`. |
| `window` | `blur_brightness`, `blur_contrast`, `blur_saturation` | Percentage controls, clamped to `0..200`. |
| `window` | `blur_noise` | Noise percentage, clamped to `0..100`. |
| `shadow` | `size` | Shadow reach in pixels; the quad extends this far around the window. |
| `shadow` | `offset_x`, `offset_y` | Shadow offset in pixels. |

When a shader uses its config block, every non-pipeline value must match a
member of a compatible type; otherwise the transactional rebuild fails and keeps
the previous programs. A config block the shader never reads is removed by the
compiler, and its values are then ignored. Backdrop blur is visible through
transparent shader/client pixels.

The optional `shadow` role draws one quad under every non-fullscreen toplevel
(outside the overview), grown by `size` and shifted by the offsets, all scaled
with animations and canvas zoom. In shadow shaders `zwwm.toplevel_rect` is the
window including its border, `zwwm.corner_radius` its outer radius, and
`zwwm.border_width` the scaled `size`. Without a shadow entry no shadows are
drawn; the packaged `shadow.frag` approximates a Gaussian-blurred rounded
rectangle and leaves the window's own area untouched.
Shadows of tiled windows are drawn beneath every tiled window, so they only
fall on what is behind the tiling layer; floating windows cast theirs onto the
windows below.

Borders are drawn over their window and grow outward from the window's edge
by a whole number of pixels. In border shaders `zwwm.texture_rect` and
`zwwm.texture_corner_radius` are that edge; computing the ring's inner edge
from them with the same coverage function as the window shader makes the two
antialiasing ramps complementary, so the ring stays exactly `width` wide. A
bordered window's `clip_rect` reaches one pixel under its ring so that edge
never shows what is behind the window.

Use renderer-provided `zwwm.corner_radius`, `zwwm.border_width`, and
`zwwm.clip_radius` for final geometry. They already include animation and
endless-canvas zoom scaling; using fixed config pixels directly makes rounding
change proportion at different zoom levels.

### Shader ABI

Shaders are Vulkan GLSL and start by including the compositor ABI:

```glsl
#version 450
#include "zwwm.glsl"

void main() {
  zwwm_out = zwwm_window(zwwm_texture_rect_uv()) * zwwm.opacity;
}
```

`zwwm.glsl` is built into the compositor; a reference copy is installed beside
the default shaders and copied into new user shader directories. It provides:

- `zwwm`: the per-draw `ZwwmDraw` uniform block (set 0, binding 0) with
  `draw_rect`, `toplevel_rect`, `texture_rect`, `clip_rect` (x, y, width,
  height in output pixels), `source_uv`, `color`, `opacity`, `corner_radius`,
  `border_width`, `clip_radius`, `texture_corner_radius`, `output_size`,
  `time` (monotonic seconds, wrapping after 1000), `state`
  (`ZWWM_STATE_FOCUSED`, `ZWWM_STATE_FULLSCREEN`, `ZWWM_STATE_POPUP`),
  `flags` (`ZWWM_HAS_TEXTURE`, ...), and `texture_transform`.
- Inputs `zwwm_uv` (client texture coordinates), `zwwm_local` (pixels within
  `zwwm.draw_rect`), `zwwm_position` (output pixels), and the premultiplied
  output `zwwm_out`.
- Texture helpers `zwwm_window(uv)`, `zwwm_backdrop(uv)` (sharp scene below
  this toplevel), `zwwm_blurred_backdrop(uv)` (configured blur, or sharp),
  `zwwm_background(uv)` and `zwwm_background_size()` for the wallpaper.
- `zwwm_screen_uv()`, `zwwm_texture_rect_uv()`, `zwwm_transform()`,
  `zwwm_rounded_rect_distance()`, and `zwwm_coverage()`.

Coordinates are Vulkan-native: `gl_FragCoord` and every pixel rectangle have a
top-left origin, and screen-space textures are stored top-down, so backdrops are
sampled with `zwwm_screen_uv()` directly. `zwwm.toplevel_rect` gives every draw
in a managed surface tree the same root coordinate system, while
`zwwm.draw_rect` identifies the current client surface or border. The default
window shader demonstrates clipping and correct sampling of undersized client
buffers without stretching.

Descriptors are limited to the ABI and the optional config block; push
constants, storage buffers, other bindings, and filesystem `#include`s are
rejected when compiling. Shaders written for the former OpenGL ES ABI
(`#version 300 es`) are rejected with a porting hint: replace loose `uniform`s
with `zwwm.*` fields and config block members, `fragment_color` with
`zwwm_out`, and drop any `gl_FragCoord` Y flips.

Set `ZWWM_VULKAN_VALIDATION=1` to run with the Vulkan validation layer, and
`ZWWM_VULKAN_DEVICE=NAME` to prefer a GPU whose name contains `NAME` in nested
sessions (direct sessions always render on the GPU driving each DRM card).

The compositor loads its default wallpaper from
`/etc/xdg/zwwm/background/background.png` (or its packaged data copy) and uses
it as a center-cropped, full-output background. It is not copied into the user
configuration directory or resolved relative to `config.zw`. The compositor
draws it independently of user shaders. An optional background shader can draw
over it, before scene surfaces and layer-shell wallpaper clients; it covers
`zwwm.draw_rect` (the output, or a scene card in the overview) and receives
`zwwm.time`.
Animating a shader does not itself schedule frames, so continuous
animation requires another active repaint source such as a configured animated
effect.

User shader alpha currently affects presentation only. Pointer hit testing
continues to use compositor-managed window geometry.

## Animations

Configs written for 1.2 keep working. To move an older `animations` block to
the per-animation sections and named curves described below, run
`zwwm-migrate-config [--dry-run] [FILE]`. It needs Python 3, migrates imported
files too and keeps each original as `FILE.bak`.

```zw
animations = {
  enabled = true
  duration-ms = 320
  open-duration-ms = 240
  close-duration-ms = 180
  move-duration-ms = 280
  fade-duration-ms = 160
  tag-duration-ms = 360
  cubic-bezier = { x1 = 220 y1 = 0 x2 = 300 y2 = 1000 }
  open-window = true
  resize = true
  close = true
  open-scale-per-mille = 900
  close-scale-per-mille = 800
  open-offset-px = 0
  close-offset-px = 0
  tag-scale-per-mille = 1000
  tag-parallax-per-mille = 1000
  tag-fade-per-mille = 0
  tag-transition-axis = "horizontal"
}
```

| Field | Default | Range |
|---|---:|---:|
| `enabled` | `false` | Boolean |
| `duration-ms` | `320` | `0` or greater |
| `open-duration-ms` | `0` (inherit `duration-ms`) | `0..10000` |
| `close-duration-ms` | `0` (inherit `duration-ms`) | `0..10000` |
| `move-duration-ms` | `0` (inherit `duration-ms`) | `0..10000` |
| `fade-duration-ms` | `0` (inherit the open/close duration) | `0..10000` |
| `tag-duration-ms` | `360` | `0..10000` |
| `overview-duration-ms` | `280` | `0..10000`; zero disables overview zoom/scroll animation |
| `open-window` | `true` | Boolean |
| `resize` | `true` | Boolean |
| `close` | `true` | Boolean |
| `open-scale-per-mille` | `900` | `500..1000` |
| `close-scale-per-mille` | `800` | `500..1000` |
| `open-offset-px` | `0` | `0..4096` |
| `close-offset-px` | `0` | `0..4096` |
| `tag-scale-per-mille` | `1000` | `500..1000` |
| `tag-parallax-per-mille` | `1000` | `0..1000` |
| `tag-fade-per-mille` | `0` | `0..1000` |
| `tag-transition-axis` | `"horizontal"` | `"horizontal"` or `"vertical"` |

Tag transitions slide along the selected axis, using the output width for
horizontal travel or its height for vertical travel. Switching to a higher tag
slides the old scene left/up and brings the new scene from the right/bottom;
switching to a lower tag reverses that direction.

Cubic Bézier points are per-mille values from `0..1000`. The configured curve
is applied directly, without an additional spring curve. Legacy `spring`
settings are accepted for config compatibility but no longer alter window or
tag transitions.

Layout geometry and window presence have independent timelines. Master-stack
and Fibonacci reflows start from the currently displayed geometry when their
targets change, without restarting the window's fade. Open/close scale and
offset follow the presence timeline; opacity uses its own fade duration.
Closing freezes the last visual state until its exit animation completes.
A client waiting for a resize buffer retains its previous image rather than
briefly entering a close/open animation. Camera motion changes geometry only.

User-driven window moves and resizes snap immediately even when `resize` is
enabled. Open, close, fullscreen, and tag transitions remain animated.

### Curves

Named curves are declared in `curves` and picked per animation. `curve` sets
the curve for every animation that does not pick its own. The built-in names
are `default` (the `cubic-bezier` above) and `linear`.

```zw
animations = {
  enabled = true
  curve = "smooth"
  curves = {
    smooth = { type = "bezier" x1 = 0.22 y1 = 0 x2 = 0.3 y2 = 1 }
    overshot = { type = "bezier" x1 = 0.05 y1 = 0.9 x2 = 0.1 y2 = 1.1 }
    pop = { type = "back" overshoot = 0.12 }
    wobbly = { type = "spring" stiffness = 260 damping = 14 mass = 1.0 }
    jelly = { type = "elastic" oscillations = 3 damping = 6 }
    ball = { type = "bounce" bounces = 2 damping = 4 }
  }
  open = { curve = "pop" duration-ms = 260 }
  close = { curve = "smooth" duration-ms = 180 enabled = true }
  move = { curve = "wobbly" duration-ms = 450 }
  fade = { curve = "linear" duration-ms = 160 }
  tag = { curve = "overshot" duration-ms = 380 }
}
```

| Type | Fields | Shape |
|---|---|---|
| `bezier` | `x1`, `x2` `0..1`; `y1`, `y2` `-1..2` | Cubic Bézier; `y` above 1 overshoots, below 0 pulls back first |
| `back` | `overshoot` `0..1` (default `0.1`) | Passes the target by `overshoot` once, then settles |
| `elastic` | `oscillations` `1..20` (3), `damping` `0..50` (6) | Swings around the target, shrinking each time |
| `bounce` | `bounces` `1..20` (2), `damping` `0..50` (4) | Hits the target and bounces back short of it |
| `spring` | `stiffness` (200), `damping` (18), `mass` (1.0) | Spring physics; less damping means more overshoot |
| `path` | `points`: 1 to 32 points | Any shape, drawn as joined lines and Bézier segments |

Bézier points take decimals (`0.25`) or whole numbers (`0`, `1`). A spring is
stretched so it settles at the end of the animation's duration, so springs
usually want a longer duration than a Bézier.

A `path` starts at `x = 0, y = 0` and runs through each point in turn; `x` is
time and `y` is progress. A point with only `x` and `y` is reached by a
straight line. A point that also has `x1`, `y1`, `x2` and `y2` is reached by a
cubic Bézier with those two control points, like an SVG `C` command. Each
point's `x` must be larger than the one before, control points' `x` must lie
between the two points they join, every `y` is `-1..2`, and the last point
must be `x = 1, y = 1`.

```zw
animations = {
  enabled = true
  curves = {
    wobble = {
      type = "path"
      points = [
        { x = 0.35 y = 1.15 x1 = 0.1 y1 = 0.6 x2 = 0.2 y2 = 1.2 },
        { x = 0.6 y = 0.96 },
        { x = 1 y = 1 x1 = 0.75 y1 = 0.96 x2 = 0.85 y2 = 1 }
      ]
    }
  }
  move = { curve = "wobble" }
}
```

`open`, `close`, `move`, `fade`, `tag` and `overview` each take `curve` and
`duration-ms`; `open`, `close` and `move` also take `enabled`, which is the
same switch as `open-window`, `close` and `resize`. `close = false` still
works. `overview.duration-ms` is the same value as `overview-duration-ms`.
Without `overview.curve` the overview zoom and scroll keep their built-in
critically damped easing; the zoom clamps at its endpoints, so overshoot only
shows on scrolling.

### Close reflow

```zw
animations = {
  enabled = true
  close-reflow = "scale"
}
```

| Field | Default | Range |
|---|---:|---:|
| `close-reflow` | `"slide"` | `"slide"` or `"scale"` |

When a window closes, `slide` animates each remaining window on its own.
With `scale`, every remaining window moves its position and
size together from where it is now to its new place, on the `move` curve and
duration, with its content stretched to fit, so a window that only grows into
the freed space stays anchored at the edge it keeps. All windows in one close
finish together: a window that reflows later in the same close starts from
where it is and catches up with the rest.

`scale` applies to `focus-fibonacci` and to layouts from layout plugins.
There, a close also keeps the split directions of the windows that take over
the freed space, so they only grow toward it instead of rotating into new
places. `master-stack` and `endless-canvas` always use `slide`.

## Layout

zwwm provides `master-stack`, `focus-fibonacci`, and `endless-canvas` layouts.

```zw
layout = {
  default = "master-stack"
  master-count = 1
  master-ratio = 60
  outer-gap = 16
  inner-gap = 12
  min-zoom-per-mille = 250
  max-zoom-per-mille = 1350
  smart-gaps = false
}
```

| Field | Default | Range or values |
|---|---:|---|
| `default` | `"master-stack"` | `"master-stack"`, `"focus-fibonacci"`, or `"endless-canvas"` |
| `master-count` | `1` | Positive integer |
| `master-ratio` | `60` | `10..90` percent |
| `outer-gap` | `16` | `0` or greater, pixels |
| `inner-gap` | `12` | `0` or greater, pixels |
| `gaps` | Not set | Fallback for both gap fields when their explicit fields are absent |
| `min-zoom-per-mille` | `250` | Positive canvas zoom minimum; `1000` is 1.0x |
| `max-zoom-per-mille` | `1350` | Positive canvas zoom maximum; must be at least the minimum |
| `smart-gaps` | `false` | Removes outer gaps when only one tiled window is visible |

`focus-fibonacci` is a persistent, focus-driven split layout. A newly tiled
window divides the currently focused tiled window into equal halves. Split
orientation alternates horizontally and vertically at each tree depth, forming
a Fibonacci-style spiral as windows are added along the focused branch. If the
focused window is not tiled on that output and tag, the newest tiled leaf is
split. Closing or floating a window collapses its sibling branch without
rearranging unrelated branches. `outer-gap`, `inner-gap`, and `smart-gaps`
apply normally; `master-count` and `master-ratio` only affect `master-stack`.

`endless-canvas` places managed native and Xwayland windows in persistent world
coordinates instead of fitting them into the output work area. Drag an empty
background with the left mouse button to pan the active output and tag. Existing
Super+left window dragging moves a window in world space, while Super+right
resizes it. Camera panning follows the pointer without per-window geometry easing.
`movecluster` groups the focused window with transitively nearby windows on its
output and tag; after pressing the shortcut, left-drag to move that group. A
new top-level window (but not its child or transient dialogs) also recenters
the camera when first mapped.

While a window is moved, its edges magnetically snap beside visible windows on
the same output and tag. The resulting separation is `inner-gap`. The capture
threshold is 16 output pixels and is converted to world coordinates, so snapping
feels consistent at every zoom level. Snapped windows remain independent; moving
one does not move its neighbors.

To prevent zooming in beyond 1.0x, set `max-zoom-per-mille = 1000`.

A new native toplevel first receives an unconstrained `0x0` configure. Its first
committed `set_window_geometry` size, or its committed buffer size when no window
geometry was supplied, becomes its canvas size. Half the work area is only a
fallback before the client supplies either size. Later client-requested sizes
update the canvas after the corresponding configure is acknowledged. New windows
are centered in the current viewport and take keyboard focus. Moving focus between
windows glides the view to the focused one. Zoom that comes to rest within half a
step of 1.0x settles exactly on 1.0x, so windows stay pixel-sharp. Each output and tag retains its own pan position. Fullscreen
temporarily bypasses the canvas transform and never changes that saved pan or
the window's world geometry, so leaving fullscreen restores the window against
the same viewport position.

```zw
layout = {
  default = "focus-fibonacci"
  gaps = 10
  smart-gaps = true
}
```

## Overview backdrop

```zw
overview = {
  layout = "stack-master" -- Or "vertical-strip" (default).
  master-ratio = 60 -- Stack left, master right; accepts 10..90.
  backdrop-image = "/home/user/Pictures/overview-backdrop.png"
  backdrop-blur-radius = 24
  backdrop-blur-passes = 3
  scene-radius = 24
}
```

The PNG image fills the output using a centered cover crop. Backdrop image and
blur are applied only outside overview scenes. Use an empty image path for the
usual background, radius `0..128` (default 0), and passes `1..8` (default 3).
Relative image paths in `.zw` files resolve beside the entry-point config.
External clients set `overview.backdrop-image`, `overview.backdrop-blur-radius`,
and `overview.backdrop-blur-passes` through the window-manager protocol.
`overview.scene-radius` accepts `0..512` logical pixels (default 0), rounds scene
backgrounds and their layers during overview only, and leaves window previews
free to extend outside scene bounds.

## Input

```zw
input = {
  focus-mode = "by-click"
  reverse-mouse-scrolling = false
}
```

| Field | Default | Values |
|---|---:|---|
| `focus-mode` | `"by-click"` | `"by-click"` or `"hover"` |
| `reverse-mouse-scrolling` | `false` | Reverses mouse wheel and wheel-tilt scrolling without changing touchpad finger scrolling |

`"click"` is accepted as an alias for `"by-click"`.

## Keyboard

Keyboard fields are XKB rule names. Empty strings use libxkbcommon defaults.
The complete combination is validated before it is applied.

```zw
keyboard = {
  rules = ""
  model = ""
  layout = "us"
  variant = ""
  options = ""
}
```

Multiple layouts and variants are comma-separated. For example:

```zw
keyboard = {
  rules = ""
  model = ""
  layout = "us,de"
  variant = ",nodeadkeys"
  options = "grp:alt_shift_toggle"
}
```

## Output

`output` provides defaults for every monitor. Use `outputs = {}` to override
individual monitors by connector name. Find the names with `zwwmctl outputs`:
the direct DRM backend publishes names such as `card0-DP-1` and
`card0-HDMI-A-1`. A short name such as `DP-1` matches that connector on any
card; a full name selects a particular card. Nested mode uses `nested-1`.

```zw
output = {
  mode = "preferred"
  scale-per-mille = 1000
  bit-depth = 8
  transform = "normal"
}

outputs = {
  "DP-1" = { mode = "2560x1440@144" scale-per-mille = 1250 }
  "card0-HDMI-A-1" = { mode = "preferred" transform = "90" }
}
```

Each named entry inherits unspecified fields from `output`. Explicit full-name
entries take precedence over short-name entries. Scale and transform apply on live reload; mode and bit-depth
changes require restarting zwwm. The DRM scanout bit depth is shared by outputs
on the same graphics card. A 10-bit output is also composed at 10 bits, and its
captures keep them: screencopy offers `XBGR2101010` beside `XRGB8888`, and
`zwwm-screenshot` and the portal save 16-bit PNGs.

| Field | Default | Range or values |
|---|---:|---|
| `mode` | `"preferred"` | `"preferred"` or `"WIDTHxHEIGHT@HZ"` |
| `scale-per-mille` | `1000` | `250..8000`; `1250` means 1.25 scale |
| `bit-depth` | `8` | `8` or `10` |
| `transform` | `"normal"` | `"normal"`, `"90"`, `"180"`, `"270"` |
| `hdr` | `false` | `true` or `false` |
| `sdr-white` | `203` | `80..1000` nits |
| `max-luminance` | `0` | `0` or `100..10000` nits; `0` reads the display's EDID |
| `allow-tearing` | `false` | `true` or `false` |
| `enabled` | `true` | `true` or `false`; only in `outputs` entries |
| `position` | Automatic | `"X,Y"` in logical pixels, `-100000..100000`; only in `outputs` entries |
| `touch` | `false` | `true` or `false` |

Refresh rates may contain decimals:

```zw
output = { mode = "1920x1080@179.82" scale-per-mille = 1000 bit-depth = 10 transform = "normal" }
```

### Placement

Without `position`, monitors are placed left to right in connector-name order.
`position` puts a monitor's top-left corner at a point in the shared logical
space; sizes there are after scale and transform. Monitors without a position
follow to the right of the positioned ones. zwwm moves the whole layout so its
top-left corner is at `0,0`, and logs a warning when two monitors overlap.

```zw
outputs = {
  "DP-1" = { mode = "2560x1440@144" position = "0,0" }
  "eDP-1" = { scale-per-mille = 1500 position = "320,1440" touch = true }
  "HDMI-A-1" = { enabled = false }
}
```

`enabled = false` leaves a monitor dark and out of the layout, and live reload
turns it off or back on. When a monitor goes away, its windows move to the
active monitor and go back when it returns, unless you moved them meanwhile.

Touchscreens, tablets and other absolute pointing devices act on one monitor:
the one with `touch = true`, else the built-in panel (`eDP`, `LVDS` or `DSI`),
else the first by connector name. They follow that monitor's scale and
transform.

### HDR

`hdr = true` drives an output in HDR10: BT.2020 colors with the PQ curve and
HDR metadata sent to the display. The display's EDID must list PQ support, and
the graphics driver must offer the connector's `HDR_OUTPUT_METADATA` property;
otherwise zwwm logs why and keeps the output in SDR. HDR forces 10-bit
scanout on that graphics card, so enabling it on a card that started at 8
bits takes a restart. If the display refuses the HDR mode, zwwm falls back to
SDR and logs it.

SDR windows, the wallpaper and the cursor are shown at `sdr-white` nits, so
they look the same as in SDR. HDR content brighter than that keeps its
brightness up to `max-luminance` and is rolled off above it. With
`max-luminance = 0` zwwm uses the peak the display reports, or 1000 nits when
it reports none. `sdr-white` and `max-luminance` apply on live reload.

```zw
outputs = {
  "DP-1" = { hdr = true sdr-white = 240 max-luminance = 0 }
}
```

Apps tag HDR content with the `zwwm-hdr-v1` protocol; untagged windows are
treated as sRGB. The protocol also takes ACES content (ACES2065-1, ACEScg,
ACEScc and ACEScct) and lets an app pick the ACES 1.3 or ACES 2.0 view, like
the ACES views in Blender. ACES 2.0 renders for `max-luminance` on HDR outputs
and for 100 nits in SDR; ACES 1.3 is always an SDR view. Screenshots and screencopy of an HDR output are converted to
SDR and clip highlights above `sdr-white`.

A fullscreen game is scanned out without composition when its pixels already
match the output: HDR10 content whose reference white equals `sdr-white`.
On drivers with per-plane color pipelines (amdgpu on recent kernels), SDR
games and HDR games with another reference white are converted to the
output's PQ encoding by the display hardware and also skip composition. While
the hardware converts a game, a visible cursor switches the output back to
composition, since the conversion would also apply to the cursor.

### Tearing

`allow-tearing = true` lets fullscreen games on that output turn vsync off.
A game asks for it through `wp_tearing_control_v1`, which Mesa sends for
Vulkan's immediate present mode and a GL swap interval of 0, and which
Xwayland sends for X11 games with vsync off. Clients that speak
`zwwm-tearing-control-v1` can also pick an adaptive mode, which waits for
vsync while the game keeps up and tears only the frames that miss it, and
are told whether and why their frames tear.

Frames tear only while the game is scanned out directly: it must be
fullscreen and opaque, with no popup, overlay or rotation on the output and
no screen capture running. The graphics driver must support async atomic
page flips; zwwm presents with vsync otherwise.

```zw
outputs = {
  "DP-1" = { allow-tearing = true }
}
```

## Mobile

```zw
mobile = {
  windows = true        -- every app fills its output; dialogs are fitted and centred
  edge-swipe-size = 16  -- logical pixels; 0 disables compositor edge swipes
  hold-ms = 500         -- long-press threshold for `hold` and `tap` binds
}
```

With `windows`, each app takes the whole work area (outside layer-shell
exclusive zones) and only the most recently focused app on a tag is shown;
focusing another app raises it. Dialogs (windows with a parent, modal
xdg-dialogs and fixed-size windows) float, shrink to the work area minus
`layout.outer-gap` and stay centred, and follow their app. `rule` entries with
`floating` override this per app-id.

Touches that start within `edge-swipe-size` of an output edge go to the shell
through `zwwm-edge-swipe-v1` (installed under `share/zwwm/protocols`) instead of
to clients, as long as a client listens for that edge.

`ZWWM_DRM_DEVICES` restricts the direct backend to a colon-separated list of
DRM cards, for example `/dev/dri/card1` or a `/dev/dri/by-path/*` link.

## Xwayland

```zw
xwayland = {
  zero-scaling = true
}
```

| Field | Default | Values |
|---|---:|---|
| `zero-scaling` | `true` | Renders X11 windows at the output's real pixels instead of stretching them |

With `zero-scaling`, X11 apps see unscaled pixels and get `Xft.dpi` set to 96
times the largest output scale, so toolkits that read it draw at the right size.
Apps that ignore it look small; set `zero-scaling = false` to stretch them
instead. With mixed scales, X11 windows are sharp on the output with the largest
scale and scaled down on the others.

## Environment

`environment` sets variables in the compositor process. Programs launched by
bindings inherit them. Reloading applies the newly configured values, but
variables removed from the object are not unset from the already running
process.

```zw
TERMINAL = "ghostty"

environment = {
  XDG_CURRENT_DESKTOP = "zwwm"
  XDG_SESSION_DESKTOP = "zwwm"
  XDG_SESSION_TYPE = "wayland"
  XCURSOR_SIZE = "24"
  XCURSOR_THEME = "Bibata-Modern-Classic"
  TERMINAL = $TERMINAL
}
```

Names must be valid shell identifiers. Values must be strings or uppercase
string-variable references.

`XCURSOR_THEME` and `XCURSOR_SIZE` provide the startup cursor theme. They use
the standard Xcursor theme format used by Wayland compositors. To change both
for the running compositor without editing the environment, use:

```sh
zwwmctl setcursor "Bibata-Modern-Classic" 24
```

This runtime override is not written back to `config.zw`.

## Autostart

Native C++ plugins can be loaded with `plugins = ["/absolute/path/plugin.so"]`.
Each plugin may define live-reloadable options under `plugin-settings = {
pluginname = { option = value } }`. See [PLUGINS.md](PLUGINS.md) for the API and
build instructions.

`exec-sh-on-startup` runs commands once after zwwm initializes its backend,
Wayland socket, and Xwayland integration, then presents its first frame. It does
not require the optional portal helper. Commands inherit the configured
environment, `WAYLAND_DISPLAY`, and, when enabled, `DISPLAY`.

```zw
PANEL = "waybar"
exec-sh-on-startup = [$PANEL, "swww-daemon"]
```

Each nonempty entry is executed as `sh -c COMMAND`, with `sh` resolved through
`PATH` for NixOS compatibility. Live configuration reloads do not rerun startup
commands; restart zwwm to apply changes to this setting.

## Window Rules

Window rules use shell-style glob matching. A rule may match `app-id`, `title`,
or both. When both are present, both must match. Rules are evaluated in
declaration order; later matching values override earlier values.

<!-- config-check: skip -->
```zw
rule = {
  match = { app-id = "org.example.*" title = "Preferences" }
  set = {
    floating = true
    size = "60%x70%"
    window-shader = "blur"
    border-shader = "border"
    opacity = 95
  }
}
```

| Match field | Type | Meaning |
|---|---|---|
| `app-id` | String glob | Native Wayland app ID or Xwayland application class |
| `title` | String glob | Window title |

| Set field | Type | Range or format |
|---|---|---|
| `floating` | Boolean | Select tiled or floating placement |
| `size` | String | `WIDTHxHEIGHT` pixels or `WIDTH%xHEIGHT%` of the work area |
| `window-shader` | Registered shader name | Selects a shader with role `window` |
| `border-shader` | Registered shader name | Selects a shader with role `border` |
| `opacity` | Integer | `0..100` percent |

Examples:

<!-- config-check: skip -->
```zw
rule = { match = { app-id = "foot" } set = { opacity = 92 window-shader = "blur" } }
rule = { match = { title = "Picture-in-Picture" } set = { floating = true size = "30%x30%" } }
```

Rules apply to native XDG toplevels. Xwayland also has metadata-based automatic
floating for transient, modal, splash, dialog, utility, menu, and fixed-size
windows.

## Layer Rules

Layer rules match layer-shell namespaces with shell-style globs. Layer blur is
disabled unless a matching rule enables it or assigns a nonzero radius.

```zw
layer-rule = {
  match = { namespace = "waybar" }
  set = { blur = true blur-radius = 10 ignore-alpha = 10 opacity = 92 }
}
```

| Field | Type | Range |
|---|---|---|
| `match.namespace` | Nonempty string glob | Layer-shell namespace |
| `set.blur` | Boolean | `true` selects radius 8; `false` selects radius 0 |
| `set.blur-radius` | Integer | `0..64`; an explicit radius overrides the radius selected by `set.blur` |
| `set.ignore-alpha` | Integer | `0..100`; pixels at or below this alpha percentage do not receive backdrop blur |
| `set.opacity` | Integer | `0..100` percent |

Later matching layer rules replace the complete accumulated layer effect.

## Reloading

Saving the active file triggers live reload. A configured binding can also
reload explicitly:

```zw
bind = Mod4, R, reload, ""
```

The equivalent Wayland manager command is:

```sh
zwwmctl reload
```

To check a file without starting a session, run `zwwm --check-config FILE`. It
prints every error and warning with its location and exits non-zero when the
file would be rejected.

Other control and inspection commands include:

```sh
zwwmctl status
zwwmctl outputs
zwwmctl clients
zwwmctl tags
zwwmctl layers
zwwmctl camera
zwwmctl camera -j
zwwmctl keyboard
zwwmctl keyboard -j
zwwmctl states
zwwmctl listen
zwwmctl dispatch focus left
zwwmctl rebuild-switch-shaders
zwwmctl setcursor "Bibata-Modern-Classic" 24
```

`camera` reports one row per output for its active tag: connector, output ID,
tag, world X, world Y, zoom level, and whether the output is active. JSON output
returns these as named fields in a `cameras` array. Camera reporting requires
manager protocol version 4.

`states` prints one JSON snapshot containing clients, active tags, camera
position and zoom for every output, and the effective keyboard layout.
`listen` streams JSON change events; each line identifies the changed category
and contains its current data. Both require manager protocol version 6.

`keyboard` reports the effective XKB layout name and zero-based group. It
requires manager protocol version 5.

Successful reloads update layout, rendering, input, keyboard state, logical
output scale and transform, bindings, rules, animations, and environment
values. Existing processes keep their own inherited environment. Restart zwwm
after changing the requested DRM mode or bit depth.

## Current Caveats

- Configuration compatibility is not guaranteed yet.
- Input-method popup surfaces (candidate windows) are accepted but not drawn yet.
- Unknown settings produce diagnostics; misspelled fields should not be relied
  upon being ignored.

For a complete ready-to-run configuration, see `zwwm/data/config.zw`.
