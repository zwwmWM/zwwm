`zwwmctl` reads the state of a running zwwm and controls it. Add `-j` or `--json` at the end for JSON output.

```sh
zwwmctl clients -j
zwwmctl dispatch tag 2
```

## Read state

| Command | Shows |
|---|---|
| `status` | Protocol version and the number of outputs, clients and layers |
| `outputs` | Monitors with position, size, mode, scale, transform and bit depth, and all available modes |
| `clients` | Windows with position, size and output |
| `windows` | Every window on every tag, with its tag number |
| `tags` | Active tag on each monitor |
| `layers` | Layer surfaces such as panels, with priority, exclusive zone, blur and opacity |
| `camera` | Endless canvas position and zoom on each monitor |
| `keyboard` | Active keyboard layout |
| `states` | Clients, tags, cameras and keyboard together, always as JSON |
| `ping` | Whether zwwm answers |
| `version` | Output format version |

`output` is another name for `outputs`. `zwwmctl --version` prints the program's own version.

### Window state

In `windows`, `state` is a sum of these values:

| Value | Meaning |
|---:|---|
| 1 | Mapped |
| 2 | Focused |
| 4 | Floating |
| 8 | Fullscreen |
| 16 | Modal |
| 32 | Hidden, because its tag isn't active |

## Change things

| Command | Effect |
|---|---|
| `reload` | Load the config again |
| `rebuild-switch-shaders` | Compile the shaders again and switch to them |
| `setcursor THEME SIZE` | Change the cursor until the next restart. Size is 1 to 1024 |
| `dispatch ACTION [ARG]` | Run an action |

`dispatch` takes these actions:

| Action | Argument |
|---|---|
| `exec` | Shell command |
| `focus` | Nothing, or `left`, `right`, `up`, `down` |
| `focusoutput`, `movetooutput` | `left`, `right`, `up`, `down`, `next`, `previous` or a connector name |
| `tag`, `movetotag` | `1` to `9` |
| `killactive`, `togglefloating`, `toggle-fullscreen`, `movecluster` | None |
| `zoomin`, `zoomout` | None. Endless canvas only |
| `pan` | Horizontal and vertical distance, such as `"120 -40"`. Endless canvas only |
| `pan-end` | None. Settles the camera after a series of `pan` calls |
| `overview` | Nothing to toggle, or `on`, `off` |
| `exit` | None. `killsession` does the same |
| `plugin.NAME` | Whatever the [plugin](../../PLUGINS.md) defines |

## Follow changes

`listen` prints one JSON object per line. Each has an `event` and the new data for it:

```sh
zwwmctl listen
```

| Event | Data field |
|---|---|
| `window` | `clients` |
| `tag` | `tags` |
| `camera` | `cameras` |
| `keyboard` | `keyboard` |

`events` prints only the names of events as they happen. List the ones you want, or none for all of them: `ready`, `config`, `tag`, `window`, `layer`, `output`, `shutdown`, `camera`, `keyboard`.

```sh
zwwmctl events tag window -j
```

## In scripts

`zwwmctl` exits with 0 on success and 1 on failure. With `-j`, replies have an `ok` field, and failures carry an `error` text.

```sh
zwwmctl windows -j | jq -r '.windows[] | "\(.tag) \(.app_id)"'
```

The same data is available to any Wayland client through the `ext_zwwm_manager_v1` protocol.
