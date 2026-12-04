#!/usr/bin/env python3
"""Check that every design of the live demo loads in a browser.

    python3 demo/check_site.py SITE_DIR

Serves SITE_DIR (made by assemble_site.py) on a local port and opens each
design's viewer page in headless Chrome (Playwright, with the installed
Chrome: `pip install playwright`, no browser download). A design passes once
the viewer logs that its netlist is loaded, names its expected top and
answers its start trace (demo.js) with some nets, with no error logged
(naja's warnings are not errors). Exits non-zero if any design fails, or if
a design (a file or a directory of RTL) has no notice in designs/NOTICE.txt.
"""

import functools
import http.server
import json
import re
import sys
import threading
import time
from pathlib import Path

from playwright.sync_api import sync_playwright

# demo.js id -> the top design naja must find in it.
EXPECTED_TOPS = {
    "tinyrocket": "RocketTile",
    "ibex": "ibex_top",
}
LOAD_TIMEOUT_S = 240
# How the viewer logs a design loaded, whatever its kind.
LOADED = ("LocalSNLProvider: Verilog loaded", "LocalSNLProvider: SystemVerilog loaded")
# How the viewer logs each message it gets.
RECEIVED = "Message received: "


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def serve(site_dir: Path) -> http.server.ThreadingHTTPServer:
    handler = functools.partial(QuietHandler, directory=str(site_dir))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def start_nets(lines: list[str]) -> int:
    """The nets of the start trace's reply, as the viewer logs it (0 until
    it's there)."""
    for line in lines:
        if not line.startswith(RECEIVED):
            continue
        try:
            message = json.loads(line[len(RECEIVED):])
        except ValueError:
            continue
        if message.get("response") == "trace_driver_response":
            return len(message.get("equipotentials", []))
    return 0


def check_design(browser, base_url: str, design: str, top: str) -> bool:
    lines = []
    errors = []

    def on_console(message):
        lines.append(message.text)
        # The browser asks for a favicon the site doesn't have: not an error.
        if message.type == "error" and not message.location.get("url", "").endswith("favicon.ico"):
            errors.append(message.text)

    def on_page_error(error):
        lines.append(f"Uncaught: {error}")
        errors.append(str(error))

    page = browser.new_page(viewport={"width": 1280, "height": 800})
    page.on("console", on_console)
    page.on("pageerror", on_page_error)
    start = time.monotonic()
    page.goto(f"{base_url}/viewer.html?design={design}")
    # "(explicit)" when the page names the top (SystemVerilog, VHDL).
    loaded = re.compile(r"^Top design(?: \(explicit\))?: " + re.escape(top) + r"$")
    ok = False
    while not errors and time.monotonic() - start < LOAD_TIMEOUT_S:
        if any(line.startswith(LOADED) for line in lines) and any(
                loaded.match(line) for line in lines) and start_nets(lines):
            # A few frames more: drawing the design must not fail either.
            page.wait_for_timeout(2000)
            ok = not errors
            break
        page.wait_for_timeout(250)
    elapsed = time.monotonic() - start
    page.close()
    status = "ok" if ok else "FAILED"
    print(f"{design}: {status} in {elapsed:.1f} s (expected top {top}, "
          f"start trace of {start_nets(lines)} nets)")
    if not ok:
        for line in lines:
            print(f"  {line}")
    return ok


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    site_dir = Path(argv[1])
    demo_js = (site_dir / "demo.js").read_text(encoding="utf-8")
    designs = re.findall(r"^  (\w+): \{", demo_js, re.MULTILINE)
    if sorted(designs) != sorted(EXPECTED_TOPS):
        print(f"demo.js lists {json.dumps(designs)}, this check expects "
              f"{json.dumps(sorted(EXPECTED_TOPS))}: update EXPECTED_TOPS",
              file=sys.stderr)
        return 1
    notice = site_dir / "designs" / "NOTICE.txt"
    notice_text = notice.read_text(encoding="utf-8") if notice.exists() else ""
    designs_dir = site_dir / "designs"
    unnoticed = [path.name for path in sorted(designs_dir.glob("*.gz"))
                 if f"\n{path.name}\n" not in f"\n{notice_text}"]
    unnoticed += [f"{path.name}/" for path in sorted(designs_dir.iterdir())
                  if path.is_dir() and path.name != "LICENSES" and f"\n{path.name}/: " not in f"\n{notice_text}"]
    if unnoticed:
        print(f"{notice}: no notice for {', '.join(unnoticed)}", file=sys.stderr)
        return 1
    server = serve(site_dir)
    base_url = f"http://127.0.0.1:{server.server_address[1]}"
    try:
        with sync_playwright() as playwright:
            browser = playwright.chromium.launch(
                channel="chrome",
                args=["--use-angle=swiftshader", "--enable-unsafe-swiftshader"])
            results = [check_design(browser, base_url, design, EXPECTED_TOPS[design])
                       for design in designs]
            browser.close()
    finally:
        server.shutdown()
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
