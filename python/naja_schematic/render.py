"""SVG and PNG export with no browser and no display: export_svg(),
export_svgs(), export_png() and the `naja-schematic render` command.

The drawing is made by naja-schematic-render, the viewer built with no
window (no SDL, GL or naja; shipped in the platform wheels in bin/). It is
driven over its stdin/stdout like a browser viewer over its WebSocket: its
requests are answered here, by a session.ViewerSession on the design in the
current NLUniverse -- the same answers the notebook widget gets -- so the
SVG is what File > Export Schematic as SVG... saves from a viewer showing
the same things, and designs whose primitives were built in Python draw
with their full modeling (gate symbols, clock pins, traces crossing them).

What to draw is pushed as the host pushes it to a viewer: focus_instance
(an instance alone, every pin open; with "add" for the next ones), show_net
(a net as a colored one-net trace, or with "trace" its fan-in cone), then
export_svg and/or export_png. Every drawing starts with the view options
(protocol.view_options(): instance labels, fanout grid and summaries) in
full, so one drawing's options never carry over to the next. Targets are
resolved here first, so one that doesn't resolve raises ValueError and
nothing is drawn.

The universe is read on the calling thread, while export_svg() runs: in an
application serving it to viewers too, call it under that server's lock
(ViewerServer.lock).
"""
import argparse
import base64
import collections
import json
import logging
import os
import re
import subprocess
import sys
import threading
import types
from pathlib import Path

from najaeda import naja

from . import protocol, session

log = logging.getLogger("naja_schematic")

BIN_DIR = Path(__file__).parent / "bin"
RENDERER_NAME = "naja-schematic-render" + (".exe" if sys.platform == "win32" else "")
# Seconds one drawing may take before the renderer is stopped.
DEFAULT_TIMEOUT = 120.0


class RenderError(RuntimeError):
    """The renderer is missing, failed, or had nothing to draw."""


def renderer_path():
    """Path of the naja-schematic-render executable: $NAJA_SCHEMATIC_RENDER
    (a locally built one, for a development checkout), else the one in this
    package's bin/ (platform wheels). Raises RenderError when there is none."""
    override = os.environ.get("NAJA_SCHEMATIC_RENDER")
    path = Path(override) if override else BIN_DIR / RENDERER_NAME
    if path.is_file() and not override and not os.access(path, os.X_OK):
        # An install that dropped the executable bit (some unpackers do).
        try:
            path.chmod(path.stat().st_mode | 0o111)
        except OSError:
            pass
    if path.is_file() and os.access(path, os.X_OK):
        return path
    if override:
        raise RenderError(f"NAJA_SCHEMATIC_RENDER={override}: not an executable file")
    raise RenderError(
        "this naja-schematic install has no SVG renderer (bin/naja-schematic-render): "
        "it ships in the platform wheels (Linux x86_64/aarch64, macOS, Windows x64); on "
        "other platforms build "
        "it from a source checkout (cmake -DNAJA_SCHEMATIC_RENDER_ONLY=ON) and set "
        "NAJA_SCHEMATIC_RENDER to its path")


# -- what to draw -------------------------------------------------------------

def _is_net_target(target):
    # What session.net_pin() takes, as opposed to an instance
    # (session.instance_paths()). A tuple is (instance, terminal[, bit]).
    if isinstance(target, tuple):
        return True
    if isinstance(target, dict):
        return "terminal" in target or "term_id" in target
    if hasattr(target, "termID") or hasattr(target, "equi"):  # najaeda Term, Equipotential
        return True
    if hasattr(target, "pathIDs") and (hasattr(target, "net") or hasattr(target, "net_concat")):
        return True  # najaeda Net
    return isinstance(target, (naja.SNLOccurrence, naja.SNLInstTerm, naja.SNLBitTerm,
                               naja.SNLBusTerm, naja.SNLEquipotential))


def _as_list(targets):
    # One target or a list of them. A tuple is one pin, (instance,
    # terminal[, bit]); a list (or set, or generator) holds targets.
    if targets is None or targets == ():
        return []
    if isinstance(targets, (list, set, frozenset, types.GeneratorType)):
        return list(targets)
    return [targets]


def drawing_pushes(targets=None, *, nets=None, instances=None, traces=None, style=None,
                   view_options=None, svg=True, png_scale=None, signal_trace=None, trace_time=None,
                   trace_per_bit=False, timing=None, timing_path=None):
    """The pushes drawing these targets on a fresh view: the view options
    (`view_options` over protocol.DEFAULT_VIEW_OPTIONS), the styling
    (`style`, see session.style_response()), the instances (the first one
    alone, the next ones added), then the nets, then the traces; ending
    with export_svg (unless svg=False) and export_png when `png_scale` is
    given. Raises ValueError (TypeError for an unsupported kind) for one
    that doesn't resolve, RenderError when there is nothing to draw. See
    export_svg() for the targets."""
    if not svg and png_scale is None:
        raise RenderError("no output asked for: SVG and/or PNG")
    options = protocol.view_options({**protocol.DEFAULT_VIEW_OPTIONS, **(view_options or {})})
    png_push = protocol.export_png(png_scale) if png_scale is not None else None
    inst_targets, net_targets = [], []
    for target in _as_list(targets):
        (net_targets if _is_net_target(target) else inst_targets).append(target)
    inst_targets += _as_list(instances)
    net_targets += _as_list(nets)
    trace_targets = _as_list(traces)
    if not (inst_targets or net_targets or trace_targets or timing is not None):
        raise RenderError("nothing to draw: give instances, nets, traces or timing")

    pushes = [protocol.design_changed(), options]  # a clean view: no tree, schematic or selection
    if style is not None:
        # After design_changed: the root load it starts clears the styling,
        # and is answered before the next push is handled.
        pushes.append(session.style_response(style))
    if signal_trace is not None:
        from .values import SignalTrace
        if not isinstance(signal_trace, SignalTrace):
            raise TypeError("signal_trace must be a SignalTrace")
        if trace_time is None:
            raise ValueError("trace_time is required with signal_trace")
        pushes.append(signal_trace.response(trace_time))
    elif trace_time is not None:
        raise ValueError("trace_time requires signal_trace")
    if timing is not None:
        # First: the path replaces the view, the rest is added to it.
        message = (timing if timing_path is None and isinstance(timing, dict)
                   and timing.get("response") else
                   session.timing_paths_response(timing, timing_path or 0))
        if message["show"] is None:
            raise RenderError("nothing to draw: no timing paths")
        pushes.append(message)
    elif timing_path is not None:
        raise ValueError("timing_path requires timing")
    for i, target in enumerate(inst_targets):
        names, ids = session.instance_paths(target)
        if not ids:
            raise ValueError("the top design has no box to draw: draw nets or traces "
                             "on its ports instead")
        pushes.append(protocol.focus_instance(names, ids, add=i > 0 or timing is not None))
    for trace, pin_targets in ((False, net_targets), (True, trace_targets)):
        for target in pin_targets:
            pin = session.net_pin(target)
            if trace and trace_per_bit and "bits" in pin:
                for bit in pin["bits"]:
                    bit_pin = session.net_pin((pin["id_path"], pin["term_id"], bit))
                    pushes.append(protocol.show_net(
                        pin["id_path"], pin["term_id"], bit, path=pin["path"],
                        label=bit_pin["label"].removesuffix(" (net)"), trace=True))
            else:
                label = pin["label"].removesuffix(" (net)") if trace else pin["label"]
                pushes.append(protocol.show_net(
                    pin["id_path"], pin["term_id"], pin["bit"], bits=pin.get("bits"),
                    path=pin["path"], label=label, trace=trace))
    if svg:
        pushes.append(protocol.export_svg())
    if png_push is not None:
        pushes.append(png_push)
    return pushes


# -- the renderer process -----------------------------------------------------

class Renderer:
    """One naja-schematic-render process, drawing one SVG per render()
    call on the design in the current NLUniverse. A context manager;
    close() ends the process."""

    def __init__(self, source_roots=(), source_maps=()):
        self._session = session.ViewerSession(source_roots=source_roots,
                                              source_maps=source_maps)
        self._proc = subprocess.Popen(
            [str(renderer_path())], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, encoding="utf-8", bufsize=1)
        # True while the renderer waits for the answer to its render_idle:
        # the next drawing's pushes.
        self._idle = False
        self._timeout_hit = False
        self._stderr = collections.deque(maxlen=40)
        self._stderr_thread = threading.Thread(target=self._drain_stderr, daemon=True,
                                               name="naja-schematic-render-stderr")
        self._stderr_thread.start()

    def _drain_stderr(self):
        for line in self._proc.stderr:
            self._stderr.append(line.rstrip("\n"))
            log.debug("renderer: %s", line.rstrip("\n"))

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def close(self):
        if self._proc.poll() is None:
            try:
                self._proc.stdin.close()  # the renderer exits at end of input
            except OSError:
                pass
            try:
                self._proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self._proc.kill()
                self._proc.wait()
        self._stderr_thread.join(timeout=5)

    def _failure(self, what):
        self.close()
        tail = "\n".join(self._stderr)
        return RenderError(f"naja-schematic-render {what} (exit code {self._proc.returncode})"
                           + (f":\n{tail}" if tail else ""))

    def _write(self, messages):
        try:
            self._proc.stdin.write(json.dumps(messages) + "\n")
            self._proc.stdin.flush()
        except (BrokenPipeError, OSError):
            raise self._failure("stopped") from None

    def render(self, pushes, timeout=DEFAULT_TIMEOUT):
        """Draw on a fresh view what `pushes` (drawing_pushes()) ask for;
        returns the SVG. Raises RenderError when nothing got drawn, or when
        it takes more than `timeout` seconds (None: no limit; the renderer
        is then stopped)."""
        return self.render_outputs(pushes, timeout)["svg"]

    def render_outputs(self, pushes, timeout=DEFAULT_TIMEOUT):
        """As render(), returning every output the pushes ask for:
        {"svg": str, "png": bytes}, as asked."""
        timer = None
        if timeout is not None:
            timer = threading.Timer(timeout, self._timed_out)
            timer.daemon = True
            timer.start()
        try:
            return self._render(pushes)
        except RenderError:
            if self._timeout_hit:
                raise RenderError(f"naja-schematic-render took more than {timeout} s: "
                                  "stopped") from None
            raise
        finally:
            if timer is not None:
                timer.cancel()

    def _timed_out(self):
        self._timeout_hit = True
        self._proc.kill()

    def _render(self, pushes):
        pending, outputs, errors = list(pushes), {}, []
        wanted = {p["response"].removeprefix("export_") for p in pushes
                  if p.get("response") in ("export_svg", "export_png")}
        if self._idle:
            self._idle = False
            self._write(pending)
            pending = None
        while True:
            line = self._proc.stdout.readline()
            if not line:
                raise self._failure("stopped")
            message = json.loads(line)
            kind = message.get("request")
            if kind == "render_idle":
                if pending is None:
                    self._idle = True  # drawn; waits for the next render()
                    break
                self._write(pending)
                pending = None
                continue
            if kind == "svg_exported":
                outputs["svg"] = message.get("svg") or ""
                self._write([])
                continue
            if kind == "png_exported":
                data = message.get("png") or ""
                outputs["png"] = base64.b64decode(data) if data else b""
                self._write([])
                continue
            try:
                replies = [json.loads(r) for r in self._session.answer(line)]
            except Exception as e:  # answered, so the renderer doesn't wait forever
                log.exception("Failed to answer the renderer's %s", kind)
                errors.append(f"{kind}: {e}")
                replies = [{"response": "error", "request": kind, "message": str(e)}]
            self._write(replies)
        if errors:
            raise RenderError("; ".join(errors))
        if any(not outputs.get(kind) for kind in wanted):
            if "png" in wanted and not outputs.get("png") and (outputs.get("svg") or "svg" not in wanted):
                raise RenderError("nothing was drawn, or the PNG would be over 120 million "
                                  "pixels: lower the scale")
            raise RenderError("nothing was drawn")
        return outputs


def _with_decorations(view_options, title, caption, legend, hide_ui_glyphs):
    """`view_options` with the export decorations given as arguments (None:
    not given) over it."""
    given = {key: value for key, value in (("title", title), ("caption", caption),
                                           ("legend", legend),
                                           ("hide_ui_glyphs", hide_ui_glyphs))
             if value is not None}
    return {**(view_options or {}), **given} if given else view_options


def _write_svg(path, svg):
    # newline="": the same bytes on every platform (no CRLF on Windows).
    Path(path).write_text(svg, encoding="utf-8", newline="")


def export_svg(targets=None, path=None, *, nets=None, instances=None, traces=None,
               style=None, view_options=None, title=None, caption=None, legend=None,
               hide_ui_glyphs=None, timeout=DEFAULT_TIMEOUT, source_roots=(),
               source_maps=(), signal_trace=None, trace_time=None, trace_per_bit=False,
               timing=None, timing_path=None):
    """Draw part of the design in the current NLUniverse as an SVG
    schematic, with no browser or display; returns the SVG, also written to
    `path` when given.

    `targets` is one target or a list of them, each sorted by kind: an
    instance (a najaeda Instance, a naja SNLPath, a list of instance ids or
    of names -- a path, top excluded -- or a str, one name, a child of the
    top) or a pin (anything show_net() takes: a najaeda Term, Net or
    Equipotential, a naja SNLOccurrence, SNLInstTerm, top-level term or
    SNLEquipotential, or a tuple (instance, terminal[, bit])). So
    ["u1", "u2"] is two instances, [["u1", "u2"]] one (u2 inside u1).
    `instances`, `nets` and `traces` name targets of one kind each:

    - an instance is drawn as a box with every pin open, as the viewer's
      show_instance() draws it; the first one selected (highlighted);
    - a net target draws the nets on its pin or selected range as one
      colored trace, as the tree's Show Equipotential;
    - a trace is the pin's combinational fan-in cone, back to flops, ports
      and blackboxes, as the tree's Trace to Driver.

    `nets` and `traces` also accept the CLI text and dict forms, such as
    "u1:D[3:1]" or {"terminal": "D", "bits": [3, 1]}. A bus or range uses
    one color unless `trace_per_bit=True` splits its fan-in cones by bit.

    `style` colors, widens, fills and labels nets, instances and pins in
    the drawing, as Schematic.style() does in a viewer (see
    session.style_response() for its items): e.g. a net in orange, its
    sinks tinted, with no SVG post-processing. A style color wins over the
    nets' and traces' own colors.

    `timing` draws one of a timing engine's paths, `timing_path` (an index,
    default 0): its cells shaded and its nets labeled by delay. A list of
    paths or a {"paths": [...]} document, see timing_paths_response().

    `signal_trace` is a SignalTrace sampled at integer `trace_time`; both
    arguments are required together. Captured values and known reference
    mismatches are drawn by the renderer (see docs/signal_values.md).

    `view_options` sets how the drawing is made, over the defaults (see
    protocol.view_options()): e.g. {"instance_label": "both"} puts each
    cell's model under its box, {"max_sinks": 16, "group_by": "model"}
    gathers a net's sinks past the 16th into summary boxes.

    `title` and `caption` put text in a band above / below the drawing,
    `legend=True` a swatch and label below it for each trace and each net
    a style labels, `hide_ui_glyphs=True` leaves out the open-pin stubs
    and "more pins" dots, which mean something only in a viewer: the
    view_options keys of the same names (protocol.view_options()), given
    here for short.

    The SVG is structured: each drawn net is a <g class="net"> (its
    wires, junction dots, bus marks and label) with data-net, data-driver
    ("u1/u2:Q", or a top-level port's name), data-driver-id-path ("3,7")
    and data-label (a style label); each box a <g class="instance"> with
    data-path ("u1/u2"), data-id-path and data-model; each top-level port
    flag a <g class="port"> with data-name and data-direction; each
    fanout summary a <g class="summary"> with data-group and data-count;
    each module frame a <g class="module">. When a name makes the text
    path ambiguous (it holds "/" or ":", or is anonymous), data-path-json
    / data-driver-json give it as JSON as well.

    Raises ValueError (TypeError for an unsupported kind) when a target
    doesn't resolve -- nothing is drawn then -- and RenderError when there
    is no renderer, nothing to draw, or the drawing takes more than
    `timeout` seconds. `source_roots`/`source_maps` are as for
    ViewerSession (they don't change the drawing)."""
    pushes = drawing_pushes(targets, nets=nets, instances=instances, traces=traces,
                            style=style, signal_trace=signal_trace, trace_time=trace_time,
                            trace_per_bit=trace_per_bit, timing=timing, timing_path=timing_path,
                            view_options=_with_decorations(view_options, title, caption,
                                                           legend, hide_ui_glyphs))
    with Renderer(source_roots, source_maps) as renderer:
        svg = renderer.render(pushes, timeout)
    if path is not None:
        _write_svg(path, svg)
    return svg


def export_png(targets=None, path=None, *, scale=1.0, nets=None, instances=None,
               traces=None, style=None, view_options=None, title=None, caption=None,
               legend=None, hide_ui_glyphs=None, timeout=DEFAULT_TIMEOUT,
               source_roots=(), source_maps=(), signal_trace=None, trace_time=None, trace_per_bit=False,
               timing=None, timing_path=None):
    """export_svg()'s drawing as a PNG image: returns its bytes, also
    written to `path` when given. `scale` is the number of pixels per SVG
    pixel (0 < scale <= 64): text, strokes and shapes are drawn at that
    resolution, not enlarged, over a white background. The other
    arguments are export_svg()'s (title, caption and legend drawn the same
    way). Raises RenderError also when the image would be over 120 million
    pixels."""
    pushes = drawing_pushes(targets, nets=nets, instances=instances, traces=traces,
                            style=style, signal_trace=signal_trace, trace_time=trace_time,
                            trace_per_bit=trace_per_bit, timing=timing, timing_path=timing_path,
                            view_options=_with_decorations(view_options, title, caption,
                                                           legend, hide_ui_glyphs),
                            svg=False, png_scale=scale)
    with Renderer(source_roots, source_maps) as renderer:
        png = renderer.render_outputs(pushes, timeout)["png"]
    if path is not None:
        Path(path).write_bytes(png)
    return png


def export_svgs(jobs, *, timeout=DEFAULT_TIMEOUT, source_roots=(), source_maps=()):
    """Several export_svg() drawings with one renderer process; returns
    their SVGs, in order. Each job is a dict of export_svg()'s arguments:
    "targets", "path", "nets", "instances", "traces", "style",
    "view_options", "title", "caption", "legend", "hide_ui_glyphs",
    "signal_trace", "trace_time", "trace_per_bit", "timing", "timing_path". Every job is
    resolved before anything is drawn, and files are written only once
    all are drawn: a bad target raises without writing any. `timeout`
    applies to each drawing."""
    keys = {"targets", "path", "nets", "instances", "traces", "style", "view_options",
            "signal_trace", "trace_time", "trace_per_bit", "timing", "timing_path",
            *protocol.EXPORT_DECORATIONS}
    plans = []
    for i, job in enumerate(jobs):
        if not isinstance(job, dict):
            raise TypeError(f"job {i}: expected a dict of export_svg() arguments, "
                            f"got {type(job).__name__}")
        unknown = set(job) - keys
        if unknown:
            raise TypeError(f"job {i}: unknown keys {sorted(unknown)}")
        try:
            pushes = drawing_pushes(job.get("targets"), nets=job.get("nets"),
                                    instances=job.get("instances"),
                                    traces=job.get("traces"), style=job.get("style"),
                                    trace_per_bit=job.get("trace_per_bit", False),
                                    timing=job.get("timing"), timing_path=job.get("timing_path"),
                                    signal_trace=job.get("signal_trace"), trace_time=job.get("trace_time"),
                                    view_options=_with_decorations(
                                        job.get("view_options"), job.get("title"),
                                        job.get("caption"), job.get("legend"),
                                        job.get("hide_ui_glyphs")))
        except (ValueError, TypeError, RenderError) as e:
            raise type(e)(f"job {i}: {e}") from e
        plans.append((job.get("path"), pushes))
    if not plans:
        return []
    svgs = []
    with Renderer(source_roots, source_maps) as renderer:
        for i, (_, pushes) in enumerate(plans):
            try:
                svgs.append(renderer.render(pushes, timeout))
            except RenderError as e:
                raise RenderError(f"job {i}: {e}") from e
    for (path, _), svg in zip(plans, svgs):
        if path is not None:
            _write_svg(path, svg)
    return svgs


# -- `naja-schematic render` --------------------------------------------------
#
# Instance paths are lists everywhere in naja-schematic; on a command line
# they're also accepted as text, "u1/u2", matched against the design rather
# than split: "/" ends a name only where an instance of that name exists, so
# an escaped name containing "/" (or ":", "[") still resolves -- and an
# ambiguous one is refused, asking for the JSON form.

def _instances_matching(text):
    """Every instance-id path whose names joined with "/" spell `text`."""
    universe = naja.NLUniverse.get()
    top = universe.getTopDesign() if universe else None
    if top is None:
        raise ValueError("no design is loaded")
    if text == "":
        return [[]]
    found = []

    def walk(design, rest, ids):
        for end in [i for i, c in enumerate(rest) if c == "/"] + [len(rest)]:
            name = rest[:end]
            inst = design.getInstance(name) if name else None
            if inst is None:
                continue
            if end == len(rest):
                found.append(ids + [inst.getID()])
            else:
                walk(inst.getModel(), rest[end + 1:], ids + [inst.getID()])

    walk(top, text, [])
    return found


def _json_arg(text):
    stripped = text.lstrip()
    if stripped[:1] in ("[", "{"):
        try:
            return json.loads(stripped)
        except json.JSONDecodeError as e:
            raise ValueError(f"not valid JSON: {e}") from None
    return None


def parse_instance_arg(text):
    """--instance: a path as text ("u1/u2", matched against the design), or
    JSON: a list of ids ([3, 7]) or names (["u1", "u2"]), or an object with
    "id_path"/"path". Returns the instance id path."""
    value = _json_arg(text)
    if value is not None:
        if isinstance(value, dict):
            value = value.get("id_path", value.get("path"))
        if not isinstance(value, list):
            raise ValueError("expected a JSON list of instance ids or names, or an object "
                             "with \"id_path\" or \"path\"")
        return session.instance_paths(value)[1]
    matches = _instances_matching(text)
    if not matches:
        raise ValueError(f"no instance {text} in the design")
    if len(matches) > 1:
        raise ValueError(f"{text} names several instances ({matches}): give the JSON id "
                         "path, e.g. --instance '[3,7]'")
    return matches[0]


def parse_pin_arg(text):
    """Resolve a --net/--trace target to (instance ids, term id, selector).
    Selectors are None, one bit index, or a pair of range endpoints."""
    value = text if isinstance(text, dict) else _json_arg(text)
    if value is not None:
        by_id = isinstance(value, dict) and value.get("term_id") is not None
        if not isinstance(value, dict) or not (
                by_id or isinstance(value.get("terminal"), str)):
            raise ValueError("expected a JSON object like "
                             "{\"id_path\": [3, 7], \"terminal\": \"A\", \"bit\": 0} "
                             "(or \"term_id\": 2 for the terminal)")
        path = value.get("id_path", value.get("path", []))
        ids = session.instance_paths(path)[1] if path else []
        bit = value.get("bit")
        if "bits" in value:
            if bit is not None or not isinstance(value["bits"], (list, tuple)):
                raise ValueError("use either bit (an integer) or bits (two range endpoints)")
            bit = tuple(value["bits"])
        elif bit is not None and type(bit) is not int:
            raise ValueError("bit must be an integer")
        if by_id:
            return _pin_by_id(ids, value["term_id"], bit, text)
        return _pin_on(ids, value["terminal"], bit, text)

    pins, errors = set(), []
    splits = [i for i, c in enumerate(text) if c == ":"]
    for i in [-1] + splits:
        inst_text, term_text = text[:max(i, 0)], text[i + 1:]
        for ids in _instances_matching(inst_text):
            design = session._model_at(ids)
            for name, bit in _term_spellings(term_text):
                terms = [design.getTerm(name)]
                if name.startswith("#") and name[1:].isdigit():
                    terms.append(design.getTermByID(int(name[1:])))
                for term in terms:
                    if term is None:
                        continue
                    try:
                        pins.add(_pin_of_term(ids, term, bit, text))
                    except ValueError as e:
                        errors.append(e)
    if not pins:
        if errors:
            raise errors[0]
        raise ValueError(f"no pin {text} in the design (TERM or INST:TERM, optionally "
                         "with [BIT] or [FIRST:LAST])")
    if len(pins) > 1:
        raise ValueError(f"{text} names several pins: give it as JSON, e.g. "
                         "--net '{\"id_path\": [3, 7], \"terminal\": \"A\", \"bit\": 0}'")
    return pins.pop()


def _term_spellings(text):
    # Try the literal name as well as a terminal with a bit or range suffix.
    yield text, None
    match = re.fullmatch(r"(.+)\[(-?[0-9]+)(?::(-?[0-9]+))?\]", text)
    if match:
        name, first, last = match.groups()
        yield name, int(first) if last is None else (int(first), int(last))


def _pin_on(ids, terminal, bit, text):
    design = session._model_at(ids)
    term = design.getTerm(terminal)
    if term is None:
        raise ValueError(f"{text}: no terminal {terminal!r} on {design.getName()}")
    return _pin_of_term(ids, term, bit, text)


def _pin_by_id(ids, term_id, bit, text):
    if not protocol._is_id(term_id):
        raise ValueError(f"{text}: a term id is a non-negative integer, got {term_id!r}")
    design = session._model_at(ids)
    term = design.getTermByID(term_id)
    if term is None:
        raise ValueError(f"{text}: no term with id {term_id} on {design.getName()}")
    return _pin_of_term(ids, term, bit, text)


def _pin_of_term(ids, term, bit, text):
    term_id, selection, _ = session._pin_of(term, bit, text)
    if isinstance(selection, tuple):
        selection = None if bit is None else (selection[0], selection[-1])
    return tuple(ids), term_id, selection


def build_arg_parser():
    from .server import (add_design_arguments, add_timing_arguments, add_version_argument,
                         add_view_arguments)

    parser = argparse.ArgumentParser(
        prog="naja-schematic render",
        description="Draw part of a netlist as an SVG and/or PNG schematic, with no "
                    "browser or display. Exits non-zero, writing nothing, if a target "
                    "doesn't resolve.")
    add_version_argument(parser)
    parser.add_argument("--svg", metavar="FILE", help="SVG file to write")
    parser.add_argument("--png", metavar="FILE",
                        help="PNG file to write (the same drawing, as an image)")
    parser.add_argument("--scale", type=float, default=1.0, metavar="S",
                        help="PNG pixels per SVG pixel, 0 < S <= 64 (default 1): drawn "
                             "at that resolution, not enlarged")
    parser.add_argument("--instance", action="append", default=[], metavar="PATH",
                        dest="instances",
                        help="Instance drawn as a box with every pin open (repeatable): "
                             "u1/u2, or JSON ids [3,7] / names [\"u1\",\"u2\"]")
    parser.add_argument("--net", action="append", default=[], metavar="PIN",
                        dest="nets",
                        help="Net on a pin, drawn as a colored trace (repeatable): "
                             "TERM or INST:TERM for a scalar or whole bus, "
                             "optionally with [BIT] or [FIRST:LAST], e.g. u1:D[3:1]; "
                             "or JSON {\"path\":[\"u1\"],\"terminal\":\"D\",\"bits\":[3,1]} "
                             "(use bit for one index, omit bit/bits for the whole bus; "
                             "id_path and term_id also accepted)")
    parser.add_argument("--trace", action="append", default=[], metavar="PIN",
                        dest="traces",
                        help="Fan-in cone of a pin, back to flops, ports and blackboxes "
                             "(repeatable); same forms as --net")
    add_timing_arguments(parser)
    parser.add_argument("--trace-per-bit", action="store_true",
                        help="Use a separate trace color for each bit of a bus or range")
    parser.add_argument("--style", metavar="FILE",
                        help="Style JSON ({\"items\": [...]} or a bare array: colors, "
                             "widths, fills, labels on nets, instances and pins) drawn "
                             "into the SVG. An item names its object by "
                             "\"target\": --instance/--net text (\"u1/u2\", \"u1:A[3]\", "
                             "\"y\") or a [path, terminal(, selector)] list; or by "
                             "\"path\"/\"id_path\" (+ \"terminal\", \"bit\" or \"bits\")")
    parser.add_argument("--verbose", "-v", action="store_true", help="Log to stderr")
    add_view_arguments(parser)
    add_design_arguments(parser)
    return parser


def main(argv=None):
    from .server import (check_design_arguments, check_timing_arguments, load_design,
                         load_style_file, load_timing_file,
                         view_options_from_args)

    parser = build_arg_parser()
    args = parser.parse_args(argv)
    check_design_arguments(parser, args)
    check_timing_arguments(parser, args)
    if not (args.svg or args.png):
        parser.error("no output: give --svg and/or --png")
    if not 0 < args.scale <= 64:
        parser.error(f"--scale: expected a number in (0, 64], got {args.scale}")
    if args.scale != 1.0 and not args.png:
        parser.error("--scale applies to --png")
    if not (args.instances or args.nets or args.traces or args.timing):
        parser.error("nothing to draw: give --instance, --net, --trace and/or --timing")
    view_options = view_options_from_args(args)
    logging.basicConfig(stream=sys.stderr, format="%(message)s",
                        level=logging.DEBUG if args.verbose else logging.INFO)
    try:
        protocol.check_najaeda_version()
        renderer_path()
    except (RuntimeError, RenderError) as e:
        raise SystemExit(str(e))

    if load_design(args) is None:
        raise SystemExit("the design did not load")

    errors, instances, nets, traces = [], [], [], []
    for flag, values, parse, out in (("--instance", args.instances, parse_instance_arg, instances),
                                     ("--net", args.nets, parse_pin_arg, nets),
                                     ("--trace", args.traces, parse_pin_arg, traces)):
        for text in values:
            try:
                out.append(parse(text))
            except (ValueError, TypeError) as e:
                errors.append(f"{flag} {text}: {e}")
    style = None
    if args.style:
        try:
            style = load_style_file(args.style)
        except (OSError, ValueError) as e:
            errors.append(f"--style {args.style}: {e}")
    timing = None
    if args.timing:
        try:
            timing = load_timing_file(args.timing, args.timing_path)
        except (OSError, ValueError) as e:
            errors.append(f"--timing {args.timing}: {e}")
    if errors:
        for error in errors:
            print(error, file=sys.stderr)
        raise SystemExit(1)

    try:
        pushes = drawing_pushes(None, nets=nets, instances=instances, traces=traces,
                                style=style, view_options=view_options, svg=bool(args.svg),
                                trace_per_bit=args.trace_per_bit, timing=timing,
                                png_scale=args.scale if args.png else None)
        with Renderer() as renderer:
            outputs = renderer.render_outputs(pushes)
    except (ValueError, TypeError, RenderError) as e:
        raise SystemExit(f"render: {e}")
    # Written once both are drawn: a failure leaves neither.
    if args.svg:
        _write_svg(args.svg, outputs["svg"])
        log.info("Schematic written to %s", args.svg)
    if args.png:
        Path(args.png).write_bytes(outputs["png"])
        log.info("Schematic written to %s", args.png)
    return 0
