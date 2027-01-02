"""Transports for the naja-schematic protocol, plus the `naja-schematic` CLI.

- WebSocket (`serve()`): what the browser build connects to. The same port
  also serves the viewer page itself (index.html + the bundled wasm module),
  so `naja-schematic design.v --open` is a one-command launch.
- stdio (`serve_stdio()`): one JSON message per line on stdin/stdout, for a
  host that spawns the server as a child process (e.g. an editor extension)
  and relays messages itself.
- `ViewerServer`: the WebSocket server as an object a host application
  embeds -- started and stopped on demand, on a background thread, with
  the host's lock around the design, pushes and selection callbacks.

All answer requests through a session.ViewerSession, against whatever
design is loaded in this process's NLUniverse.
"""
import argparse
import asyncio
import contextlib
import hmac
import http
import json
import logging
import os
import secrets
import socket
import sys
import threading
import time
import urllib.parse
import webbrowser
from concurrent.futures import ThreadPoolExecutor
from glob import glob

from . import protocol
from ._bundle import static_file
from .review import Review, default_author
from .session import ViewerSession, lock_runner
from .session import style_response as session_style_response
from .session import timing_paths_response

log = logging.getLogger("naja_schematic")

DEFAULT_PORT = 8081

_CONTENT_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
}


# ---------------------------------------------------------------------------
# WebSocket (+ static viewer page) server
# ---------------------------------------------------------------------------

def _static_response(connection, request):
    # Any non-upgrade HTTP request is a request for the viewer page.
    from websockets.datastructures import Headers
    from websockets.http11 import Response

    if request.headers.get("Upgrade", "").lower() == "websocket":
        return None  # continue with the WebSocket handshake

    name = request.path.split("?", 1)[0].lstrip("/") or "index.html"
    path = static_file(name)
    if path is None:
        hint = ""
        if name == "naja-schematic.js":
            hint = (" -- the viewer bundle is not built into this install; "
                    "set NAJA_SCHEMATIC_BUNDLE to a naja-schematic.js built "
                    "with -DNAJA_SCHEMATIC_WASM_MODULE=ON")
        return connection.respond(http.HTTPStatus.NOT_FOUND, f"Not found: {name}{hint}\n")
    body = path.read_bytes()
    headers = Headers([
        ("Content-Type", _CONTENT_TYPES.get(path.suffix, "application/octet-stream")),
        ("Content-Length", str(len(body))),
        ("Cache-Control", "no-cache"),
    ])
    return Response(http.HTTPStatus.OK, http.HTTPStatus.OK.phrase, headers, body)


async def serve(host="localhost", port=DEFAULT_PORT, diagnosis=None, open_browser=False,
                source_roots=(), source_maps=(), review=None, style=None, view_options=None,
                timing=None):
    """Serve the viewer page and its WebSocket on host:port, forever."""
    from websockets.asyncio.server import serve as ws_serve
    from websockets.exceptions import ConnectionClosed

    session = ViewerSession(diagnosis=diagnosis, source_roots=source_roots,
                            source_maps=source_maps, review=review, style=style,
                            view_options=view_options, timing=timing)

    async def handle_connection(websocket):
        log.info("Client connected")
        try:
            async for message in websocket:
                log.debug("Received: %s", message)
                for reply in session.answer(message):
                    await websocket.send(reply)
        except ConnectionClosed as e:
            log.info("Client disconnected: %s", e)

    async with ws_serve(handle_connection, host, port, process_request=_static_response,
                        max_size=None):
        url = f"http://{host}:{port}/"
        log.info("Serving naja-schematic on %s (WebSocket ws://%s:%d/ws)", url, host, port)
        if open_browser:
            webbrowser.open(url)
        await asyncio.Future()  # run forever


# ---------------------------------------------------------------------------
# Embeddable server, for a host that already owns the design
# ---------------------------------------------------------------------------

_WILDCARD_HOSTS = {"", "0.0.0.0", "::"}


def _url_host(host):
    if host in _WILDCARD_HOSTS:
        return "127.0.0.1"
    return f"[{host}]" if ":" in host else host


class ViewerServer:
    """The viewer page and its WebSocket, served from a background thread
    for a host application that already holds the design in NLUniverse.

    Nothing is loaded: requests are answered from whatever design the
    universe holds when they arrive. Typical use::

        server = ViewerServer(lock=design_lock)   # port 0: any free port
        server.start()
        webbrowser.open(server.url)               # or server.open_browser()
        server.annotate(items); server.show_instance(instance)
        server.show_net(term, color="#ff8800")    # a net, as a colored trace
        svg = server.export_svg()                 # the schematic, as SVG
        server.on_select(lambda id_path, path: ...)
        with server.replacing_design():            # viewers reload the new design,
            netlist.load_gate_level_verilog(other)            # stale requests are dropped
        server.stop()

    It is also a context manager (start on enter, stop on exit).

    Serializing with the host's design operations -- give at most one of:
    - `lock`: a lock (any context manager) held around every universe
      access the viewer starts; the host holds the same lock while it
      edits the design. Must be reentrant (e.g. threading.RLock) if the
      host calls this server's methods while holding it. Without `lock` or
      `run`, the server makes its own RLock, available as `server.lock`.
    - `run`: `run(fn) -> fn()`, called for every universe access the viewer
      starts, e.g. to hand `fn` to the host's own thread and wait for it.
    Viewer requests are answered one at a time, on a worker thread, and
    `run`/`lock` see only those. The host's own calls (annotate(),
    show_instance(), show_net(), selected) touch the universe directly on the calling
    thread: make them where the host's design operations are allowed.

    Security: the WebSocket only accepts connections that present
    `token` (a random one by default, part of `url`) and, for browser
    connections, come from this server's own page or one of
    `allowed_origins` -- so another web page open in the same browser
    can't read the design. Pass token=None to turn the token off.
    The viewer can only read source files the design's source references
    name (Show Sources); relative ones are looked up in `source_roots`,
    then the current directory, and `source_maps` rewrites (FROM, TO) path
    prefixes for files recorded on another machine. `review`, a
    review.Review, is shown to and written by every viewer.
    """

    def __init__(self, host="127.0.0.1", port=0, *, lock=None, run=None,
                 token=True, allowed_origins=(), diagnosis=None, source_roots=(),
                 source_maps=(), review=None, style=None, view_options=None, timing=None):
        if lock is not None and run is not None:
            raise ValueError("pass lock or run, not both")
        if run is None:
            lock = lock if lock is not None else threading.RLock()
            run = lock_runner(lock)
        self.lock = lock
        self._host = host
        self._port = port
        self._token = secrets.token_urlsafe(16) if token is True else (token or None)
        self._allowed_origins = list(allowed_origins)
        # Selection callbacks run in order on one thread of their own: the
        # viewer's selections come from the request worker, design_changed()'s
        # (None, None) from the host, and neither may overtake the other.
        self._callbacks = ThreadPoolExecutor(max_workers=1,
                                             thread_name_prefix="naja-schematic-callbacks")
        self._session = ViewerSession(push=self._broadcast, run=run, diagnosis=diagnosis,
                                      dispatch=self._dispatch_callback,
                                      source_roots=source_roots, source_maps=source_maps,
                                      review=review, style=style, view_options=view_options,
                                      timing=timing)
        self._thread = None
        self._loop = None
        self._stopping = None
        self._executor = None
        self._start_error = None
        self._clients = set()
        self._pending = set()  # requests handed to the executor

    # -- lifecycle -----------------------------------------------------------

    def start(self):
        """Start serving; returns once the port is bound (so `url` and
        `port` are final). Returns self."""
        if self._thread is not None:
            raise RuntimeError("ViewerServer already started")
        ready = threading.Event()
        self._thread = threading.Thread(target=self._thread_main, args=(ready,),
                                        name="naja-schematic-server", daemon=True)
        self._thread.start()
        ready.wait()
        if self._start_error is not None:
            self._thread.join()
            self._thread = None
            raise self._start_error
        log.info("Serving naja-schematic on %s", self.url)
        return self

    def stop(self, timeout=5.0):
        """Close every viewer connection and the listening socket. Doesn't
        wait for a request stuck in `run` (it is abandoned). Safe to call
        more than once."""
        thread, loop = self._thread, self._loop
        if thread is None:
            return
        if loop is not None:
            try:
                loop.call_soon_threadsafe(self._stopping.set)
            except RuntimeError:  # loop already closed
                pass
        thread.join(timeout)
        self._thread = None

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc):
        self.stop()

    @property
    def running(self):
        return self._thread is not None and self._thread.is_alive()

    @property
    def host(self):
        return self._host

    @property
    def port(self):
        """The bound port (the one picked by the OS for port 0, once
        started)."""
        return self._port

    @property
    def token(self):
        return self._token

    @property
    def url(self):
        """The viewer page's URL, token included."""
        query = f"?token={self._token}" if self._token else ""
        return f"http://{_url_host(self._host)}:{self._port}/{query}"

    def open_browser(self):
        webbrowser.open(self.url)

    # -- host API ------------------------------------------------------------

    def annotate(self, items):
        """Overlay diagnosis items on every connected viewer, and on any
        that (re)loads later (see naja_schematic.diagnosis_response() for
        the item shape; an item's path may be an SNLPath or a najaeda Instance). Pass []
        to clear."""
        self._session.annotate(items)

    def style(self, items):
        """In every connected viewer, and in any that (re)loads later:
        Style nets, instances and pins: colors, stroke widths, fills and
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
        """Bind a SignalTrace to the current design, or detach it with None.

        Every connected viewer receives captured values, including after a
        reload. Call under the host's design lock when replacing the design
        concurrently. design_changed() detaches the old trace.
        """
        self._session.attach_trace(trace, time=time)

    def set_time(self, time):
        """Display captured values at/before integer time in the trace's unit.

        This updates annotations only; it does not advance a simulator.
        Values reach interactive views and their SVG exports identically.
        """
        self._session.set_time(time)

    def view_options(self, options=None, **kwargs):
        """Set how every connected viewer, and any that (re)loads later,
        draws the schematic: "instance_label" ("name", "model", "both"),
        "sink_rows", "max_sinks", "group_by" ("model", "hierarchy",
        "role", "pin"), "convergence_outline"; see
        naja_schematic.protocol.view_options(). Keys not given
        keep their value."""
        self._session.view_options(options, **kwargs)

    def show_instance(self, target):
        """Reveal, select and draw one instance in every viewer, and in any
        that (re)loads later. `target`: a naja SNLPath (or a najaeda
        netlist.Instance), a list of instance ids or of instance names (top excluded; [] = top), or
        one name for a child of the top."""
        self._session.show_instance(target)

    def show_net(self, target, *, label=None, color=None, add=True, trace=False):
        """Draw one colored trace in every viewer and replay it on reload.

        Pass a scalar, a bus or an inclusive range, such as "u1:D[3:1]".
        See session.net_pin() for all target forms. trace=True draws the
        fan-in cone and add=False clears the view before drawing.
        """
        self._session.show_net(target, label=label, color=color, add=add, trace=trace)

    def export_svg(self, path=None, callback=None, timeout=30.0):
        """The schematic as SVG (the whole sheet, as File > Export Schematic
        as SVG... saves it), from the first viewer to answer once its
        schematic shows something; also written to `path` if given.

        With `callback`, returns None at once and calls `callback(svg)`
        later, on the server's callbacks thread. Without, waits for the
        answer and returns it, raising TimeoutError after `timeout` seconds
        (None: wait forever) -- e.g. when no viewer is connected, or its
        schematic stays empty. A viewer that connects meanwhile is asked
        too. The answer is made by a viewer request, answered through
        `lock`/`run` like any other: don't wait while holding `lock`, on
        the thread `run` hops to, or in an on_select() callback."""
        if not self.running:
            raise RuntimeError("ViewerServer is not running")
        if callback is None and threading.current_thread().name.startswith(
                "naja-schematic-callbacks"):
            raise RuntimeError("export_svg() can't wait for the answer on the callbacks "
                               "thread it is delivered on: pass a callback")
        done = threading.Event()
        result = []

        def deliver(svg):
            if path is not None:
                with open(path, "w", encoding="utf-8") as f:
                    f.write(svg)
            if callback is not None:
                callback(svg)
            result.append(svg)
            done.set()

        self._session.export_svg(deliver)
        if callback is not None:
            return None
        if not done.wait(timeout):
            raise TimeoutError(
                f"no SVG from a viewer within {timeout} s ({len(self._clients)} connected): "
                "a viewer answers once its schematic shows something")
        return result[0]

    @property
    def generation(self):
        """The current design generation: 0, plus one per design_changed()."""
        return self._session.generation

    def design_changed(self, diagnosis=None, instance=None, style=None, timing=None):
        """Start the next design generation, after replacing or editing the
        design: every viewer reloads it from the root, and every request a
        viewer made for the previous design -- a query or a selection, even
        one already queued behind the host's lock, even naming ids the new
        design reuses -- is dropped unanswered. Kept diagnoses, styles,
        timing paths and focus are replaced by `diagnosis`, `style`, `timing`
        and `instance` (resolved
        against the new design; None: none), and the selection is cleared. Returns the new
        generation.

        Call it in the same critical section as the swap: before releasing
        `lock` (see replacing_design()), or, with `run=`, on the thread
        `run` hands requests to, before it runs another one. Otherwise a
        queued request could still be answered for the old generation
        against the new design in between."""
        return self._session.design_changed(diagnosis, instance, style, timing)

    @contextlib.contextmanager
    def replacing_design(self, diagnosis=None, instance=None, style=None, timing=None):
        """Replace or edit the design inside the block: `lock` is held for
        it, and design_changed(diagnosis, instance, style, timing) runs at its end, still
        under the lock (not if the block raises)::

            with server.replacing_design(diagnosis=items):
                netlist.load_gate_level_verilog(new_design)

        Only with `lock` (or the default one): with `run=`, swap on the
        thread `run` hops to and call design_changed() there."""
        if self.lock is None:
            raise RuntimeError("replacing_design() needs a lock; with run=, call "
                               "design_changed() on the thread run hops to")
        with self.lock:
            yield
            self.design_changed(diagnosis, instance, style, timing)

    def on_select(self, callback):
        """Call `callback(id_path, path)` each time a viewer selects an
        instance of the current design: its instance ids and names, top
        excluded ([] = the top design; a name is "" for an anonymous
        instance), or (None, None) when design_changed() clears the
        selection. Called in order, on a thread of the server's own, with no
        lock held; a selection is not delivered once design_changed() has
        started a newer generation. Returns `callback`, for
        remove_select_callback()."""
        return self._session.on_select(callback)

    def remove_select_callback(self, callback):
        self._session.remove_select_callback(callback)

    @property
    def selected_id_path(self):
        return self._session.selected_id_path

    @property
    def selected_path(self):
        return self._session.selected_path

    @property
    def selected(self):
        """The last selected instance as a naja SNLPath (empty for the top),
        or None if nothing is selected or it no longer exists."""
        return self._session.selected

    # -- server thread -------------------------------------------------------

    def _thread_main(self, ready):
        loop = asyncio.new_event_loop()
        self._loop = loop
        try:
            loop.run_until_complete(self._serve(ready))
        except BaseException as e:
            if not ready.is_set():
                self._start_error = e
            else:
                log.exception("naja-schematic server stopped on an error")
        finally:
            ready.set()
            self._loop = None
            loop.close()

    async def _serve(self, ready):
        from websockets.asyncio.server import serve as ws_serve

        # Bound here, not by websockets: with port 0 and a name like
        # "localhost", each address family would get a different port.
        sock = socket.create_server(
            (self._host, self._port),
            family=socket.AF_INET6 if ":" in self._host else socket.AF_INET)
        self._port = sock.getsockname()[1]
        self._stopping = asyncio.Event()
        # One worker: viewer requests are answered one at a time. Not the
        # loop's default executor, whose shutdown would wait for a request
        # stuck in the host's `run`.
        self._executor = ThreadPoolExecutor(max_workers=1,
                                            thread_name_prefix="naja-schematic-request")
        try:
            async with ws_serve(self._handle, sock=sock, origins=self._origins(),
                                process_request=self._process_request, max_size=None):
                ready.set()
                await self._stopping.wait()
                # Abandon requests still waiting for the host; their
                # handlers return, and closing the server closes the rest.
                for pending in list(self._pending):
                    pending.cancel()
        finally:
            self._executor.shutdown(wait=False, cancel_futures=True)

    def _origins(self):
        if self._host in _WILDCARD_HOSTS:
            # Reachable under names we can't know: rely on the token.
            return None
        hosts = {_url_host(self._host)}
        if self._host in ("127.0.0.1", "localhost"):
            hosts |= {"127.0.0.1", "localhost"}
        # None: a non-browser client, which sends no Origin.
        return ([f"http://{h}:{self._port}" for h in sorted(hosts)]
                + self._allowed_origins + [None])

    def _process_request(self, connection, request):
        if request.headers.get("Upgrade", "").lower() != "websocket":
            return _static_response(connection, request)
        if self._token:
            query = urllib.parse.urlsplit(request.path).query
            given = urllib.parse.parse_qs(query).get("token", [""])[0]
            if not hmac.compare_digest(given, self._token):
                return connection.respond(http.HTTPStatus.FORBIDDEN, "Bad or missing token\n")
        return None

    async def _handle(self, websocket):
        from websockets.exceptions import ConnectionClosed

        loop = asyncio.get_running_loop()
        self._clients.add(websocket)
        log.info("Viewer connected")
        try:
            async for message in websocket:
                log.debug("Received: %s", message)
                pending = loop.run_in_executor(self._executor, self._session.answer, message)
                self._pending.add(pending)
                try:
                    replies = await pending
                except asyncio.CancelledError:
                    if not pending.cancelled():
                        raise  # this task itself is being cancelled
                    return  # stop() abandoned the request
                finally:
                    self._pending.discard(pending)
                for reply in replies:
                    await websocket.send(reply)
        except ConnectionClosed as e:
            log.info("Viewer disconnected: %s", e)
        finally:
            self._clients.discard(websocket)

    def _dispatch_callback(self, fn):
        try:
            self._callbacks.submit(fn)
        except RuntimeError:  # interpreter shutting down
            pass

    def _broadcast(self, message):
        # Called on the host's thread: hand the message to the server loop.
        loop = self._loop
        if loop is None:
            return
        try:
            loop.call_soon_threadsafe(self._send_all, message)
        except RuntimeError:  # loop closed under us: nobody to send to
            pass

    def _send_all(self, message):
        from websockets.asyncio.server import broadcast
        broadcast(self._clients, message)


# ---------------------------------------------------------------------------
# stdio server
# ---------------------------------------------------------------------------

def serve_stdio(diagnosis=None, stdin=None, stdout=None, source_roots=(), source_maps=(),
                review=None, style=None, view_options=None, timing=None):
    """Answer one JSON request per stdin line with JSON lines on stdout,
    until stdin closes. Logging must not go to stdout in this mode."""
    stdin = stdin or sys.stdin
    stdout = stdout or sys.stdout
    session = ViewerSession(diagnosis=diagnosis, source_roots=source_roots,
                            source_maps=source_maps, review=review, style=style,
                            view_options=view_options, timing=timing)
    for line in stdin:
        line = line.strip()
        if not line:
            continue
        for reply in session.answer(line):
            stdout.write(reply + "\n")
        stdout.flush()


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def add_view_arguments(parser):
    """The flags setting how the schematic is drawn (protocol.view_options()),
    shared by the server and `naja-schematic render`."""
    from .protocol import FANOUT_GROUP_BY, INSTANCE_LABELS
    group = parser.add_argument_group("drawing")
    group.add_argument("--instance-label", choices=INSTANCE_LABELS,
                       help="Text on an instance: its name above it (default), its cell "
                            "model under it, or both")
    group.add_argument("--sink-rows", type=int, metavar="N",
                       help="Wrap a column of more than N sinks into a grid (default 8; "
                            "0: never)")
    group.add_argument("--max-sinks", type=int, metavar="N",
                       help="Draw the first N sinks of a net (in natural name order) and "
                            "gather the others into summary boxes that expand when clicked. "
                            "Default 32, applied when this flag is not given; 0 turns "
                            "summaries off (every sink drawn)")
    group.add_argument("--group-by", choices=FANOUT_GROUP_BY,
                       help="How gathered sinks are grouped: by cell model (default), by "
                            "the module holding them, by the receiving pin's naja role "
                            "(clock, reset, set, enable, scan, address, select, else data), or by "
                            "the receiving pin's name (pin; clock pins together)")
    group.add_argument("--no-convergence-outline", dest="convergence_outline",
                       action="store_false", default=None,
                       help="Don't outline a box two or more traces go through in "
                            "near-black (a box a style names never is)")
    group.add_argument("--title", metavar="TEXT",
                       help="Exports only: text in a band above the drawing")
    group.add_argument("--caption", metavar="TEXT",
                       help="Exports only: text in a band below the drawing")
    group.add_argument("--legend", action="store_true", default=None,
                       help="Exports only: a swatch and label for each trace and each "
                            "net a style labels, below the drawing")
    group.add_argument("--hide-ui-glyphs", action="store_true", default=None,
                       help="Exports only: no open-pin stubs and no 'more pins' dots")


def view_options_from_args(args):
    """The view options add_view_arguments()'s flags set (None: none)."""
    options = {key: getattr(args, key) for key in
               ("instance_label", "sink_rows", "max_sinks", "group_by", "convergence_outline",
                "hide_ui_glyphs",
                "title", "caption", "legend")
               if getattr(args, key, None) is not None}
    if not options:
        return None
    from .protocol import view_options
    try:
        view_options(options)
    except ValueError as e:
        raise SystemExit(f"--{str(e).split(':')[0].replace('_', '-')}: {e}")
    return options


def _source_map(value):
    # FROM=TO, split at the first "=".
    prefix, sep, replacement = value.partition("=")
    if not sep or not prefix:
        raise argparse.ArgumentTypeError(f"expected FROM=TO, got {value!r}")
    return (prefix, replacement)


def _generic(value):
    # NAME=VALUE, split at the first "=".
    name, sep, text = value.partition("=")
    if not sep or not name:
        raise argparse.ArgumentTypeError(f"expected NAME=VALUE, got {value!r}")
    return (name, text)


def add_version_argument(parser):
    """--version: this package and the naja it runs on (as About > Server;
    the desktop app prints the same line)."""
    info = protocol.server_info()
    parser.add_argument("--version", action="version",
                        version=f"naja-schematic {info['version']} "
                                f"(naja {info['naja']} {info['naja_git']})",
                        help="Print the versions of naja-schematic and naja, and exit")


def build_arg_parser():
    parser = argparse.ArgumentParser(
        prog="naja-schematic",
        description="Serve a netlist to the naja-schematic viewer (browser page "
                    "+ WebSocket, or stdio). `naja-schematic render --help`: draw it "
                    "to SVG instead, with no browser.")
    add_version_argument(parser)
    parser.add_argument("--host", default="localhost",
                        help="Interface to listen on (default: localhost)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT,
                        help=f"Port to serve on (default: {DEFAULT_PORT})")
    parser.add_argument("--open", action="store_true",
                        help="Open the viewer in a web browser once the server is up")
    parser.add_argument("--stdio", action="store_true",
                        help="Speak the protocol as JSON lines on stdin/stdout instead "
                             "of serving WebSocket/HTTP")
    parser.add_argument("--diagnosis", metavar="FILE",
                        help="Diagnosis JSON ({\"items\": [...]} or a bare array) to "
                             "push to the viewer after the design loads")
    parser.add_argument("--style", metavar="FILE",
                        help="Style JSON ({\"items\": [...]} or a bare array: colors, "
                             "widths, fills, labels on nets, instances and pins) to push "
                             "to the viewer after the design loads. An item names its object by "
                             "\"target\": --instance/--net text (\"u1/u2\", \"u1:A[3]\", "
                             "\"y\") or a [path, terminal(, bit)] list; or by "
                             "\"path\"/\"id_path\" (+ \"terminal\", \"bit\")")
    add_timing_arguments(parser)
    parser.add_argument("--source-root", action="append", default=[], metavar="DIR",
                        dest="source_roots",
                        help="Directory to look up relative source file references in "
                             "(repeatable, tried in order, then the current directory)")
    add_view_arguments(parser)
    parser.add_argument("--source-map", action="append", default=[], metavar="FROM=TO",
                        dest="source_maps", type=_source_map,
                        help="Rewrite source paths starting with FROM to start with TO "
                             "(repeatable): for files recorded on another machine, e.g. "
                             "Yosys src paths of a synthesis server")
    parser.add_argument("--review", metavar="DIR",
                        help="Review directory (threads and saved views, see "
                             "docs/review_format.md) to show and write, e.g. .naja-review")
    parser.add_argument("--author", metavar="NAME",
                        help="Author of the review comments written (default: "
                             "$NAJA_SCHEMATIC_AUTHOR, else git config user.name)")
    parser.add_argument("--snapshot", metavar="ID",
                        help="With --review and no design: open this snapshot of the "
                             "review (default: the latest one a thread was written on)")

    parser.add_argument("--verbose", "-v", action="store_true",
                        help="Log every request (to stderr)")
    add_design_arguments(parser)
    return parser


def add_design_arguments(parser):
    """The arguments naming the design to load (load_design()), shared by
    the server and `naja-schematic render`."""
    parser.add_argument("--xilinx", action="store_true",
                        help="Load Xilinx primitives")
    parser.add_argument("--py-primitives", action="append", default=[], metavar="FILE|MODULE",
                        dest="py_primitives",
                        help="Python module defining primitives (repeatable): a .py file or "
                             "an importable module name, whose load(db) is called on the "
                             "design's NLDB before the design is loaded (like najaeda's "
                             "primitives.xilinx)")
    parser.add_argument("--allow-unknown-designs", "--allow_unknown_designs",
                        dest="allow_unknown_designs", action="store_true",
                        help="Load an instance of a module nothing defines as an unknown cell "
                             "(pin directions inferred from the netlist) instead of failing "
                             "(for VHDL: a component declared but not defined)")
    parser.add_argument("--liberty", nargs="*",
                        help="Liberty files defining the primitive cells, loaded before the "
                             "design (any kind), whose instances of them bind to them")
    parser.add_argument("--verilog", type=str,
                        help="Verilog netlist to load")
    parser.add_argument("--yosys-src", action="store_true",
                        help="Verilog only: decode Yosys (* src *) attributes into source "
                             "origins, so Show Sources leads from gates back to the RTL")
    parser.add_argument("--systemverilog", "--sv", nargs="+", metavar="FILE",
                        help="SystemVerilog file(s) to load (elaborated with slang)")
    parser.add_argument("--flist", "-f", type=str, metavar="FILE",
                        help="SystemVerilog command file (slang -f syntax: sources, "
                             "+incdir+, +define+, ...); may be combined with --systemverilog")
    parser.add_argument("--vhdl", nargs="+", metavar="FILE",
                        help="VHDL file(s) to load, in any order (naja's experimental "
                             "VHDL frontend)")
    parser.add_argument("--top", type=str,
                        help="SystemVerilog/VHDL only: top module (entity) to elaborate")
    parser.add_argument("--define", "-D", action="append", metavar="NAME[=VALUE]",
                        help="SystemVerilog only: preprocessor define (repeatable)")
    parser.add_argument("--generic", action="append", default=[], metavar="NAME=VALUE",
                        dest="generics", type=_generic,
                        help="VHDL only: generic of the top entity (repeatable). The name in "
                             "any case; the value a VHDL expression (16, true, x\"00FF\") or, "
                             "for a string generic, plain text")


def check_design_arguments(parser, args, review=False):
    """Reject inconsistent design arguments (add_design_arguments()) with
    parser.error(). With `review`, no design at all is allowed (the
    review's snapshot is opened instead)."""
    is_sv = bool(args.systemverilog or args.flist)
    designs = sum(map(bool, (args.verilog, is_sv, args.vhdl)))
    if designs > 1 or not (designs or review):
        parser.error("provide one design: --verilog, --systemverilog and/or --flist, "
                     "or --vhdl" + (" (or --review alone, to open its snapshot)" if review else ""))
    if args.top and not (is_sv or args.vhdl):
        parser.error("--top only applies to --systemverilog/--flist/--vhdl")
    if args.define and not is_sv:
        parser.error("--define only applies to --systemverilog/--flist")
    if args.generics and not args.vhdl:
        parser.error("--generic only applies to --vhdl")
    names = [name for name, _ in args.generics]
    for name in names:
        # naja itself refuses two names differing only in case.
        if names.count(name) > 1:
            parser.error(f"--generic: {name} given twice")
    if (is_sv or args.vhdl) and args.yosys_src:
        parser.error("--yosys-src only applies to --verilog")
    return designs


def load_python_primitives(spec, db):
    """Call load(db) of a Python module defining primitives: `spec` is the
    path of a .py file, or an importable module name (e.g.
    "najaeda.primitives.xilinx")."""
    import importlib
    import importlib.util

    if spec.endswith(".py") or os.sep in spec or os.path.isfile(spec):
        path = os.path.abspath(spec)
        if not os.path.isfile(path):
            raise SystemExit(f"--py-primitives: no file {spec}")
        name = os.path.splitext(os.path.basename(path))[0]
        module_spec = importlib.util.spec_from_file_location(name, path)
        module = importlib.util.module_from_spec(module_spec)
        # Registered first, like an import: a module may look itself up.
        sys.modules.setdefault(name, module)
        module_spec.loader.exec_module(module)
    else:
        try:
            module = importlib.import_module(spec)
        except ImportError as e:
            raise SystemExit(f"--py-primitives: cannot import {spec}: {e}")
    if not callable(getattr(module, "load", None)):
        raise SystemExit(f"--py-primitives: {spec} has no load(db) function")
    log.info("Loading primitives from %s", spec)
    module.load(db)


def _top_db():
    """The universe's top NLDB, creating the universe and the DB if needed."""
    from najaeda import naja

    universe = naja.NLUniverse.get() or naja.NLUniverse.create()
    db = universe.getTopDB()
    if db is None:
        db = naja.NLDB.create(universe)
        universe.setTopDB(db)
    return db


# How naja's load stages read (the native app's "Loading design" dialog
# says the same, DesignLoader::stageLabel()).
_STAGE_LABELS = {
    "parse": "parsing",
    "first_pass": "reading modules",
    "second_pass": "building the netlist",
    "elaborate": "elaborating",
    "construct": "building the netlist",
    "liberty": "reading Liberty",
}


class LoadProgress:
    """naja's progress callback for a load from the command line: a line
    on the log (stderr) as each stage starts, and how far it is every
    `interval` seconds within a long one -- so a large design shows it's
    being worked on rather than looking stuck."""

    def __init__(self, what, interval=2.0, clock=time.monotonic):
        self.what = what
        self.interval = interval
        self.clock = clock
        self.stage = None
        self.last = 0.0

    def __call__(self, *, stage, detail, current, total):
        now = self.clock()
        label = _STAGE_LABELS.get(stage, stage)
        where = f" ({detail})" if detail else ""
        if stage != self.stage:
            self.stage, self.last = stage, now
            if stage != "done":
                log.info("%s: %s%s", self.what, label, where)
        elif now - self.last >= self.interval:
            self.last = now
            amount = f"{current}/{total}" if total else str(current)
            log.info("%s: %s, %s%s", self.what, label, amount, where)
        return True


def load_design(args):
    """Load the liberty files and the Verilog/SystemVerilog/VHDL design
    named by the parsed CLI arguments into the NLUniverse, through najaeda's
    raw naja API; returns the top SNLDesign."""
    from najaeda import naja

    db = _top_db()
    is_sv = bool(args.systemverilog or args.flist)
    # --stdio runs in its host's folder (an editor's workspace): no report
    # files left there, the diagnostics are logged either way.
    reports = not getattr(args, "stdio", False)
    if args.xilinx:
        log.info("Loading Xilinx primitives")
        from najaeda.primitives import xilinx
        xilinx.load(db)
    for spec in getattr(args, "py_primitives", None) or ():
        load_python_primitives(spec, db)

    if args.liberty:
        # Expand wildcards ourselves, for shells that pass them through.
        expanded_liberty_files = []
        for lib in args.liberty:
            if '*' in lib:
                expanded_liberty_files.extend(glob(lib))
            else:
                expanded_liberty_files.append(lib)
        log.info("Loading liberty files: %s", ", ".join(expanded_liberty_files))
        db.loadLibertyPrimitives(expanded_liberty_files, progress=LoadProgress("Liberty"))

    if args.vhdl:
        log.info("Loading VHDL: %s", ", ".join(args.vhdl))
        db.loadVHDL(args.vhdl, top=args.top,
                    diagnostics_report_path="naja_vhdl_diagnostics.log" if reports else None,
                    blackbox_unknown_components=bool(args.allow_unknown_designs),
                    generics=dict(args.generics),
                    progress=LoadProgress("VHDL"))
    elif is_sv:
        sv_files = args.systemverilog or []
        sources = sv_files + ([f"-f {args.flist}"] if args.flist else [])
        log.info("Loading SystemVerilog: %s", ", ".join(sources))
        db.loadSystemVerilog(
            sv_files, flist=args.flist, defines=args.define,
            diagnostics_report_path="naja_sv_diagnostics.log" if reports else None,
            blackbox_unknown_modules=bool(args.allow_unknown_designs),
            frontend_options={"slang": ["--top", args.top]} if args.top else None,
            progress=LoadProgress("SystemVerilog"))
    else:
        log.info("Loading Verilog netlist: %s", args.verilog)
        db.loadGateLevelVerilog(
            [args.verilog],
            blackbox_unknown_modules=bool(args.allow_unknown_designs),
            yosys_source_attributes=args.yosys_src,
            progress=LoadProgress("Verilog"))
    top = naja.NLUniverse.get().getTopDesign()
    log.info("Design loaded: %s", top.getName() if top else None)
    return top


def load_review_snapshot(review, snapshot=None):
    """Load one of the review's stored designs (by default the latest one a
    thread was written on) into the NLUniverse; returns the top."""
    from najaeda import naja, netlist

    from .review import is_snapshot_id

    if snapshot is None:
        snapshot = review.latest_snapshot()
        if snapshot is None:
            raise SystemExit(f"{review.directory}: no stored snapshot to open; "
                             "give the design (--verilog, --systemverilog, ...)")
    elif not is_snapshot_id(snapshot) or not review.snapshot_path(snapshot).is_dir():
        raise SystemExit(f"{review.directory}: no snapshot {snapshot!r}")
    log.info("Loading review snapshot %s", snapshot)
    netlist.load_naja_if(str(review.snapshot_path(snapshot)))
    top = naja.NLUniverse.get().getTopDesign()
    if naja.NLUniverse.get().getContentHash() != snapshot:
        # Its threads will show as written on another netlist.
        log.warning("Snapshot %s doesn't hash to its name: not stored by this "
                    "review format, or edited", snapshot)
    return top


def load_diagnosis_file(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def load_style_file(path):
    """A --style file: {"items": [...]} or a bare array of style items."""
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def load_timing_file(path, number=None):
    """A --timing file (see docs/timing_paths.md), its pins resolved against
    the loaded design: the message showing path `number`, from 1 (None: the
    file's own "show", else the first). ValueError for a bad one."""
    with open(path, encoding="utf-8") as f:
        paths = json.load(f)
    return (timing_paths_response(paths) if number is None
            else timing_paths_response(paths, number - 1))


def add_timing_arguments(parser):
    """--timing and --timing-path, shared by the server and `render`."""
    parser.add_argument("--timing", metavar="FILE",
                        help="Timing paths JSON ({\"unit\": \"ns\", \"paths\": [...]} or a bare "
                             "array), as converted from a timing engine's report: listed in "
                             "the Timing tab, one of them drawn (see docs/timing_paths.md)")
    parser.add_argument("--timing-path", type=int, metavar="N",
                        help="The path of --timing to draw, from 1 (default: the first)")


def check_timing_arguments(parser, args):
    if args.timing_path is not None:
        if not args.timing:
            parser.error("--timing-path only applies with --timing")
        if args.timing_path < 1:
            parser.error(f"--timing-path: paths are numbered from 1, got {args.timing_path}")


def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    if argv[:1] == ["render"]:
        # `naja-schematic render ...`: SVG export, no browser (render.py).
        from .render import main as render_main
        return render_main(argv[1:])
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    designs = check_design_arguments(parser, args, review=args.review is not None)
    from_review = not designs
    if args.snapshot and not from_review:
        parser.error("--snapshot only applies with --review and no design")
    if args.stdio and args.open:
        parser.error("--open does not apply to --stdio")
    check_timing_arguments(parser, args)
    if args.author and not args.review:
        parser.error("--author only applies with --review")

    # stderr only: stdout is the protocol channel in --stdio mode.
    logging.basicConfig(stream=sys.stderr, format="%(message)s",
                        level=logging.DEBUG if args.verbose else logging.INFO)
    if not args.verbose:
        logging.getLogger("websockets").setLevel(logging.WARNING)

    try:
        protocol.check_najaeda_version()
    except RuntimeError as e:
        raise SystemExit(str(e))
    info = protocol.server_info()
    log.info("%s %s, naja %s (%s)", info["name"], info["version"], info["naja"], info["naja_git"])

    protocol_out = None
    if args.stdio:
        # naja's C++ logger writes to fd 1: keep a private copy of the real
        # stdout for protocol messages and point fd 1 at stderr, so nothing
        # else can land on the protocol channel.
        sys.stdout.flush()
        protocol_out = os.fdopen(os.dup(1), "w", encoding="utf-8")
        os.dup2(2, 1)

    diagnosis = load_diagnosis_file(args.diagnosis) if args.diagnosis else None
    review = None
    if args.review:
        author = default_author(args.review, args.author)
        if author is None:
            log.warning("No review author (--author, $NAJA_SCHEMATIC_AUTHOR or git "
                        "user.name): the review is read-only")
        review = Review(args.review, author)
    if from_review:
        load_review_snapshot(review, args.snapshot)
    else:
        load_design(args)

    style = None
    if args.style:
        try:
            # Resolved against the loaded design: a bad item stops here.
            style = load_style_file(args.style)
            session_style_response(style)
        except (OSError, ValueError, TypeError) as e:
            raise SystemExit(f"--style {args.style}: {e}")

    timing = None
    if args.timing:
        try:
            timing = load_timing_file(args.timing, args.timing_path)
        except (OSError, ValueError) as e:
            raise SystemExit(f"--timing {args.timing}: {e}")

    view_options = view_options_from_args(args)
    if args.stdio:
        serve_stdio(diagnosis, stdout=protocol_out, source_roots=args.source_roots,
                    source_maps=args.source_maps, review=review, style=style,
                    view_options=view_options, timing=timing)
        return
    try:
        asyncio.run(serve(args.host, args.port, diagnosis, args.open, args.source_roots,
                          args.source_maps, review, style, view_options, timing))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
