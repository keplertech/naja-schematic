"""Jupyter/Colab/VSCode-notebook view of the loaded netlist (anywidget).

The viewer runs in the notebook's output area; its requests come back to
this kernel over the widget comm channel and are answered by
protocol.handle_request() against the live NLUniverse -- so a view shows
the netlist as the notebook has built or edited it so far.
"""
import functools

import anywidget
import traitlets

from ._bundle import STATIC_DIR, bundle_path
from .session import ViewerSession, instance_path, instance_paths, selected_instance  # noqa: F401


@functools.cache
def _widget_esm():
    bundle = bundle_path()
    if bundle is None:
        raise RuntimeError(
            "The naja-schematic viewer bundle is not part of this install. "
            "Install a released wheel (pip install naja-schematic), or build "
            "it with -DNAJA_SCHEMATIC_WASM_MODULE=ON and point "
            "NAJA_SCHEMATIC_BUNDLE at the resulting naja-schematic.js.")
    # The bundle is a classic script defining createNajaSchematic; the glue
    # appended after it is the ES module anywidget loads.
    return (bundle.read_text(encoding="utf-8") + "\n"
            + (STATIC_DIR / "widget.js").read_text(encoding="utf-8"))


class Schematic(anywidget.AnyWidget):
    """An interactive naja-schematic view of the design in NLUniverse."""

    height = traitlets.Int(600).tag(sync=True)
    # The instance selected in the viewer -- clicked in its tree or
    # schematic, or set by show_instance() -- as its id path (top excluded,
    # najaeda's Instance.pathIDs) and its name path ("" for an anonymous
    # level). None until something is selected. Kernel-side only (not
    # synced): the viewer reports changes as instance_selected messages.
    # Observe them with on_select(), or traitlets' observe(..., names=
    # "selected_id_path") -- not "selected_path": anonymous siblings share
    # a name path, so moving between them wouldn't change it.
    selected_id_path = traitlets.List(default_value=None, allow_none=True)
    selected_path = traitlets.List(default_value=None, allow_none=True)
    # The schematic as SVG, from the last export_svg(); None before.
    # Kernel-side only, like the selection.
    svg = traitlets.Unicode(default_value=None, allow_none=True)

    def __init__(self, source_roots=(), source_maps=(), review=None, **kwargs):
        # Read before AnyWidget.__init__, which turns it into a synced trait.
        # Not a class attribute: that would read the bundle at import time
        # and fail the import when no bundle is installed.
        self._esm = _widget_esm()
        super().__init__(**kwargs)
        # Requests are answered on the kernel thread, like the cells that
        # edit the design, so the session's default runner is enough.
        self._session = ViewerSession(push=self._send_json, source_roots=source_roots,
                                      source_maps=source_maps, review=review)
        self._session.on_select(self._on_viewer_selection)
        self.on_msg(self._on_viewer_message)

    def _send_json(self, message):
        self.send({"json": message})

    def _on_viewer_message(self, _widget, content, _buffers):
        message = content.get("json") if isinstance(content, dict) else None
        if not isinstance(message, str):
            return
        for reply in self._session.answer(message):
            self._send_json(reply)

    def _on_viewer_selection(self, ids, path):
        # Names first: on_select() observes the ids, and its callback may
        # read both.
        self.selected_path = path
        self.selected_id_path = ids

    def annotate(self, items):
        """Overlay diagnosis items on the view (and keep them across reloads).

        `items`: a list of diagnosis dicts -- kind ("instance"|"net"),
        id_path (instance ids, root excluded; preferred) and/or path
        (instance names, root excluded; or a naja SNLPath / najaeda
        netlist.Instance, turned into both), terminal (nets only), severity
        ("info"|"warning"|"error"), message, source -- or a
        {"items": [...]} document, as File > Load Diagnosis JSON... reads.
        Anonymous instances can only be flagged by id_path (or an
        SNLPath/Instance). Pass [] to clear.
        """
        self._session.annotate(items)

    def style(self, items):
        """Style nets, instances and pins: colors, stroke widths, fills and
        labels, kept across reloads until the next call (or
        design_changed()); [] clears. `items` is a list of dicts (or a
        {"items": [...]} document, as `--style` files hold):

        - "kind": "net" (the whole net through a pin: its wires),
          "instance" (a box) or "term" (one pin);
        - the object: "target" -- an instance as show_instance() takes it,
          a pin as show_net() does -- or "id_path"/"path" (the instance,
          or the one containing the pin; [] = a top-level port) plus
          "terminal" or "term_id" and an optional "bit" (absent: every bit);
        - "color" ("#rrggbb", "#rrggbbaa" or an (r, g, b[, a]) tuple): a
          net's wires, an instance's outline, a pin's tick; "width" (SVG px
          at 1x); "fill": an instance's body (a translucent one tints the
          default fill); "label": drawn instead of an instance's or pin's
          name, or on a net's wire.

        Items are resolved now (a bad one raises ValueError). Several items
        on one object merge in order. Diagnosis colors win over styles, and
        styles over trace colors. Kept in SVG exports.
        """
        self._session.style(items)

    def timing_paths(self, paths, **kwargs):
        """List a timing engine's paths in the viewer's Timing tab, kept
        across reloads until the next call (or design_changed()), and draw
        one in place of the view, its cells shaded and its nets labeled by
        delay: path `show`, an index, by default the first; None for none.
        `paths` is a list of dicts, each with "points", the pins the path
        goes through as the engine names them, and its numbers; or a
        {"paths": [...], "unit": "ns"} document, as `--timing` files hold.
        [] clears. A pin that isn't in the design raises ValueError. See
        naja_schematic.timing_paths_response()."""
        self._session.timing_paths(paths, **kwargs)

    def attach_trace(self, trace, *, time=0):
        """Attach captured signal values to this notebook view; None clears.

        See SignalTrace for explicit signal/pin bindings. A design change
        detaches the trace so old IDs cannot annotate a new elaboration.
        """
        self._session.attach_trace(trace, time=time)

    def set_time(self, time):
        """Show captured values at/before integer time in the attached trace."""
        self._session.set_time(time)

    def view_options(self, options=None, **kwargs):
        """Set how the schematic is drawn, kept across reloads (keys not
        given keep their value):

        - instance_label: "name" (above a box, the default), "model" (its
          cell model under it) or "both";
        - sink_rows: a column of more sinks than this becomes a grid
          (default 8; 0: never);
        - max_sinks: a net with more sinks draws the first ones (natural
          name order) and gathers the rest into summary boxes, which
          expand when clicked (default 32, applied when not given; 0
          turns summaries off). Its driver is always drawn;
        - group_by: how sinks are gathered: "model" (the default),
          "hierarchy", "role" (the receiving pin's naja role: clock,
          reset, enable, ..., data) or "pin" (the receiving pin's name);
        - convergence_outline: False drops the near-black outline of a
          box two traces go through (default True).

        Kept in SVG exports."""
        self._session.view_options(options, **kwargs)

    def show_instance(self, target):
        """Bring one hierarchical instance into view.

        `target`: a naja SNLPath (or a najaeda netlist.Instance), a list of
        instance ids or of instance names (top excluded; [] = the top
        design), or one name for a child of the top. Anonymous instances are
        reached by path or ids. The viewer opens the tree down to it, selects it, shows its
        properties, and draws it alone in the schematic with all its pins,
        ready to be extended pin by pin. Kept across view reloads.
        """
        self._session.show_instance(target)

    def show_net(self, target, *, label=None, color=None, add=True, trace=False):
        """Draw the selected pin's nets as one colored trace.

        Pass a scalar, a bus or an inclusive range, such as "u1:D[3:1]".
        Targets also accept dicts, pin tuples and najaeda objects. See
        session.net_pin() for the supported forms. trace=True draws the
        fan-in cone and add=False clears the view before drawing.
        """
        self._session.show_net(target, label=label, color=color, add=add, trace=trace)

    def export_svg(self, path=None, callback=None):
        """Ask the view for its schematic as SVG: the whole sheet, as File >
        Export Schematic as SVG... saves it. The view answers once it is
        displayed and its schematic shows something -- after this cell, since
        the kernel reads the view's messages between cells. The SVG then
        lands in `svg`, is written to `path` if given, and is passed to
        `callback(svg)`, e.g. to update a display:

            out = display(Markdown("Waiting for the view..."), display_id=True)
            view.export_svg("view.svg", lambda svg: out.update(SVG(svg)))
        """
        def done(svg):
            if path is not None:
                with open(path, "w", encoding="utf-8") as f:
                    f.write(svg)
            self.svg = svg
            if callback is not None:
                callback(svg)
        self._session.export_svg(done)

    def design_changed(self, diagnosis=None, instance=None, style=None, timing=None):
        """Refresh this view after the design was replaced or edited in
        later cells, instead of calling show() again. Kept diagnoses, styles,
        timing paths and focus are replaced by `diagnosis`, `style`, `timing` and `instance`
        (resolved against the new design; None: none), and the selection is
        cleared. What
        the view asked about or selected in the previous design is ignored,
        even if it arrives later. Returns the new design generation."""
        return self._session.design_changed(diagnosis, instance, style, timing)

    @property
    def selected(self):
        """The instance selected in the viewer, as a naja SNLPath (empty for
        a selected root; `getTailInstance()`/`getModel()` give the instance
        and its model), or None if nothing is selected or it no longer
        exists in the netlist. `selected_id_path` has the same selection as
        ids (najaeda's `netlist.Instance(ids)` takes them)."""
        return selected_instance(self.selected_id_path, self.selected_path)

    def on_select(self, callback):
        """Call `callback(instance)` each time the viewer's selection changes
        (`instance` as returned by `selected`). Returns the traitlets handler,
        for `unobserve(handler, names="selected_id_path")`."""
        def handler(_change):
            callback(self.selected)
        self.observe(handler, names="selected_id_path")
        return handler


def show(instance=None, *, height=600, diagnosis=None, style=None, source_roots=(),
         source_maps=(), review=None, view_options=None, timing=None):
    """Display a view of the design currently loaded with najaeda.

    Evaluate it as the last expression of a cell (or pass it to
    IPython.display.display). Requests are answered from the live netlist,
    so run show() again after editing the design to get a fresh view.
    `instance` starts the view on one instance, e.g. show(inst),
    show(["u1", "u2"]) or show([3, 0]) (see Schematic.show_instance).
    `source_roots` lists the directories relative source file references
    (Show Sources) are looked up in, before the current directory;
    `source_maps`, (FROM, TO) path prefixes to rewrite for files recorded on
    another machine, e.g. [("/home/ci/flow", "/work/flow")]. `review`, a
    naja_schematic.Review, shows its threads and lets the viewer add to it.
    `diagnosis`, `style`, `view_options` and `timing` are passed to
    Schematic.annotate(), Schematic.style(), Schematic.view_options() and
    Schematic.timing_paths().
    """
    # (anywidget itself turns on Colab's custom widget manager.)
    view = Schematic(height=height, source_roots=source_roots, source_maps=source_maps,
                     review=review)
    if diagnosis is not None:
        view.annotate(diagnosis)
    if style is not None:
        view.style(style)
    if view_options is not None:
        view.view_options(view_options)
    if timing is not None:
        view.timing_paths(timing)
    if instance is not None:
        view.show_instance(instance)
    return view
