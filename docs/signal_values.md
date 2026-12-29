# Captured signal values

`SignalTrace` connects captured signal changes to explicit schematic pins. A
host selects a time; the schematic annotates the nets already drawn. The same
API works with `ViewerServer`, notebook `Schematic`, and SVG/PNG exports. It
does not depend on a waveform viewer, parse capture files, run a simulation,
or infer which signal belongs to which pin. Those are host responsibilities.

## Python API

After loading a design containing instance `reg` with output `Q`:

```python
from naja_schematic import SignalTrace, ViewerServer, export_svg

trace = SignalTrace(
    {
        "actual": {"width": 1, "changes": [(0, "0"), (10, "1")]},
        "expected": {"width": 1, "changes": [(0, "0")]},
    },
    [{"signal": "actual", "reference": "expected",
      "target": (["reg"], "Q"), "label": "state"}],
    unit="ps",
)

with ViewerServer() as server:
    server.show_net((["reg"], "Q"))
    server.attach_trace(trace, time=0)
    server.set_time(10)  # state = 1 (ref 0) [changed]
    # Keep the server running while a viewer is connected.

export_svg(nets=[(["reg"], "Q")], signal_trace=trace, trace_time=10,
           path="state.svg")
```

A notebook `Schematic` exposes the same `attach_trace()` and `set_time()`
methods. `attach_trace(None)` clears the overlay. Attaching validates every
binding before replacing the previous trace. Root reloads and reconnects
replay the latest snapshot; `design_changed()` detaches it, since IDs may be
reused by a new elaboration. The host must hold its design lock while changing
the design or resolving bindings. Concurrent sampling that would overwrite a
newer selection raises `RuntimeError`.

`export_png()` and each `export_svgs()` job also accept `signal_trace` and
`trace_time`. Both arguments are required together. An exported sample has no
previous selection, so it has no `[changed]` markers.

## Captures and addresses

Signal IDs are arbitrary nonempty strings. Each capture has a positive integer
`width` and strictly increasing `(time, value)` changes. Times are nonnegative
Python integers, with no floating-point conversion. Supported units are `fs`,
`ps`, `ns`, `us`, `ms`, `s` and `tick`; the unit labels the ticks and performs no
conversion. Empty captures are allowed.

Values are binary strings of exactly `width` characters, using `0`, `1`, `X`
and `Z` (case is normalized). Characters run from the declared `msb` to `lsb`;
the default range is `[width-1:0]`. Ascending ranges are supported:

```python
trace = SignalTrace(
    {"bus": {"width": 4, "msb": 0, "lsb": 3,
             "changes": [(8, "X01Z")]}},
    [{"signal": "bus", "path": [], "terminal": "data"}],
)
assert trace.value_at("bus", 7) is None
assert trace.value_at("bus", 8, bit=3) == "Z"
```

Each binding names a `signal` and either:

- `target`: any pin accepted by `show_net()`, such as a terminal object or
  `(instance_path, terminal_name[, bit])`;
- an explicit `path` or `id_path`, plus `terminal` or `term_id`, and optional
  `bit`. Empty paths mean the top design. IDs take precedence over names.

Do not mix `target` with explicit address fields. Anonymous instances and pins
need IDs. Whole bus pins expand into bit bindings using the capture's declared
indices. A vector bound to a scalar pin needs an explicit `signal_bit`. A
`reference` names a capture of the same width and range. Optional `label`
replaces the signal ID in annotations. Duplicate bindings to the same canonical
net are rejected, even when they name different pins on that net.

Python resolves each binding to its canonical driver in the current design.
Nothing is matched by approximate names or guessed hierarchy. Loading a trace
from a file requires an adapter to supply captures and these explicit bindings.

## Rendering semantics

Sampling returns the last change at or before the selected time. Before the
first change it returns `None`, displayed as `unavailable`, distinct from `X`
and `Z`. A known binary value differing from a known binary reference is red.
Unknown or unavailable actual values use a neutral wire color. Other known
values retain the existing style or trace color. Reference `X`, `Z` or missing
samples do not produce a known mismatch.

A sampled value is never structural: a net captured at `0` (or `X`, `Z`) is
only labeled. Structural constants are drawn from the host's connectivity
metadata. A literal on an input gets a symbol at the pin, and a named
constant net is drawn with its routed source. See "Constant sources" in
`CLAUDE.md`.

Value text is appended to a host style label when one exists; otherwise it
uses the binding label. Widths and other style attributes are preserved. A
value mismatch overrides a host wire color; diagnosis colors, when enabled,
retain their existing priority. Clearing values restores the host styles.
`[changed]` compares actual values at the previous and current selected times,
including backward selections; both samples must be available. It does not
mean a transition occurred at precisely the selected tick.

The shared schematic painter renders these labels and colors in interactive
views and exports. The API does not introduce time controls into the viewer;
the host chooses the selected time and any waveform UI.

## Snapshot protocol

Hosts using the wire protocol can send a complete `signal_values_response`:

```json
{
  "response": "signal_values_response",
  "time": "1152921504606846976",
  "unit": "ps",
  "items": [
    {"id_path": [1], "term_id": 2, "value": "1", "reference": "0",
     "label": "state", "changed": true}
  ]
}
```

`time` is a decimal string to preserve exact large integers across transports.
`items` use resolved pin addresses (`id_path`/`path`, `term_id`/`terminal`,
optional `bit`), never `target`. `value` is required and nullable; `reference`
is optional and nullable; `label` and `changed` are optional. Values must be
nonempty binary strings; available references must have the same width as the
value. Python sends one scalar value per resolved net bit.

An item may name a net instead of a pin, as a simulation names its signals:
`path` (the instance names down to the design holding it, `[]` = the top),
`net` (its name there, no range), its whole `value`, msb first, and its
declared `msb`/`lsb` (both absent for a scalar):

```json
{"path": ["cpu"], "net": "o_wreg0", "msb": 5, "lsb": 0, "value": "001010"}
```

It's read on whatever carries the net's bits, under any of the net's names
across the hierarchy: a merged bus wire reads as one hexadecimal value next to
its driver pin (`0x0a`; a digit with an unknown bit reads `x`, `z` or `?`), a
bit as itself. No name is drawn with it, and the room it takes doesn't depend
on the value, so a new sample never moves the drawing. Nets nothing shown
carries are ignored, so a host can send every signal it has: nets shown
later (an instance opened, a pin clicked) then have their values at once.
A pin on a module frame's edge shows its net's value next to its name, inside
the frame, so an opened module reads on its own. Zoomed out until pin rows
nearly touch, values are no longer drawn; a wire's tooltip always gives its
value and the selected time. `reference`,
`label` and `changed` don't apply to these items. A label from a style or a pin
item takes precedence.

### Value formats

Right-click a wire that shows a value of several bits, then **Show Value As**:

| Menu | `format` | 8 bits holding `11111010` |
| --- | --- | --- |
| Hexadecimal (default) | `hex` | `0xfa` |
| Binary | `binary` | `0b11111010` |
| Unsigned Decimal | `unsigned` | `250` |
| Signed Decimal | `signed` | `-6` (two's complement) |
| ASCII | `ascii` | `"."` |

ASCII writes a byte per character, most significant first, `.` for an
unprintable one. Bytes are counted from the lsb; a width that isn't a multiple
of 8 has its first byte zero-extended. Decimal and ASCII can't say which bits
are unknown, so a value with any `x`, `z` or missing bit is written in hex
until they're all known: `0x` tells the two apart. A single bit is always
itself. Exports show the chosen format.

A format belongs to the net, under every name it's captured by: it stays when
its bus is split and merged again, or its module opened. The viewer keeps the
choices while it's open, through new samples and design reloads, but **saves
nothing itself**: it tells its host, which can.

```json
{"request": "value_format_selected", "format": "ascii",
 "signals": [{"path": [], "net": "o_dat"}, {"path": ["cpu"], "net": "o_wdata"}]}
```

`signals` are the names the net is captured under, as in the items. There's no
reply. To bring a saved choice back (or to set a format of its own), the host
sends `"format"` with the net's item:

```json
{"path": ["cpu"], "net": "o_wdata", "msb": 7, "lsb": 0, "value": "01001000",
 "format": "ascii"}
```

A choice made in the menu wins over the item's `format`, for as long as the
viewer is open. Signals are named, not numbered, so saved formats still apply
after the design is loaded again or edited, as long as the names remain. The
live demo's waveform page (`demo/waves/waves.js`) keeps them in the browser's
storage. Pin items have no `format`: the Python API sends those, a bit each.

Every valid response replaces the complete snapshot atomically. An empty
`items` array clears annotations. Malformed responses leave the previous
snapshot intact. The native store validates addresses structurally; the host
must resolve them against its design. Conflicting raw bindings on the same
drawn net display `conflicting value bindings` instead of silently choosing a
value. Root loading clears the native snapshot; persistent hosts must replay
it after the root response, as the Python session does. Messages follow the
session's existing design-generation protocol.
