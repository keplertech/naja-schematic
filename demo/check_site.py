#!/usr/bin/env python3
"""Check that every design of the live demo loads in a browser.

    python3 demo/check_site.py SITE_DIR

Serves SITE_DIR (made by assemble_site.py) on a local port and opens each
design's viewer page in headless Chrome (Playwright, with the installed
Chrome: `pip install playwright`, no browser download). A design passes once
the viewer logs that its netlist is loaded, names its expected top and
answers its start trace (demo.js) with some nets, with no error logged
(naja's warnings are not errors), and its tour (tour.js) opens by itself
and steps through to its end. The Ibex sleep cone must include a correctly
classified word-level AND. On a phone, the page says the viewer needs a
mouse instead. The waveform page (waves/) must link its two halves: the
waveform cursor's time reaches the schematic's values, a wire clicked its
waveform, on the top sheet and inside the opened CPU. SERV's folder for
VSCode (serv-vscode.zip) must hold every file and signal it names. Exits non-zero if any design fails, or if
a design (a file or a directory of RTL) has no notice in designs/NOTICE.txt.
"""

import functools
import http.server
import json
import re
import sys
import threading
import time
import zipfile
from pathlib import Path

from playwright.sync_api import sync_playwright

# demo.js id -> the top design naja must find in it.
EXPECTED_TOPS = {
    "tinyrocket": "RocketTile",
    "ibex": "ibex_top",
    "microwatt": "core",
    "cvfpu": "fpnew_fma",
    "cva6": "cva6_example_obi",
    "opentitan": "aes",
}
# The designs shown with their waveforms, on a page of their own (waves/).
WAVES = {"serv": "serv_rf_top"}
LOAD_TIMEOUT_S = 240
# How the viewer logs a design loaded, whatever its kind.
LOADED = ("LocalSNLProvider: Verilog loaded", "LocalSNLProvider: SystemVerilog loaded",
          "LocalSNLProvider: VHDL loaded")
# Run before the page's own scripts: collects every message the viewer
# gets (Module.najaOnMessage), the log keeping only the start of each.
# The page defines Module itself (var Module = {...}), so the hook is set
# on whatever object it assigns.
COLLECT_MESSAGES = """
window.najaMessages = [];
let najaModule;
Object.defineProperty(window, 'Module', {
  configurable: true,
  get() { return najaModule; },
  set(value) {
    // (The viewer's script assigns the page's object again: by then the page
    // may have put a hook of its own on it, calling this one.)
    if (value && typeof value === 'object' && value !== najaModule)
      value.najaOnMessage = (json) => window.najaMessages.push(json);
    najaModule = value;
  },
});
"""


class QuietHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass


def serve(site_dir: Path) -> http.server.ThreadingHTTPServer:
    handler = functools.partial(QuietHandler, directory=str(site_dir))
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


def start_trace(messages: list[str]) -> dict:
    """The start trace's reply, as the viewer got it."""
    for text in messages:
        try:
            message = json.loads(text)
        except ValueError:
            continue
        if message.get("response") == "trace_driver_response":
            return message
    return {}


def start_nets(messages: list[str]) -> int:
    return len(start_trace(messages).get("equipotentials", []))


def check_ibex_word_gates(messages: list[str]) -> bool:
    """The sleep cone must retain its word-level AND, classified as a gate."""
    saw_word_and = False
    for net in start_trace(messages).get("equipotentials", []):
        for occurrence in net.get("occurrences", []):
            path = occurrence.get("path", [])
            if not path:
                continue
            gate = re.fullmatch(r"naja_bitwise_(\w+)__n\d+_w(\d+)", path[-1][2])
            if not gate:
                continue
            kind, width = gate.groups()
            expected = "inv" if kind == "not" else kind
            if occurrence.get("primitive_type") != expected:
                print(f"ibex: {path[-1][2]} classified as {occurrence.get('primitive_type')}")
                return False
            saw_word_and |= kind == "and" and int(width) > 1
    if not saw_word_and:
        print("ibex: start trace has no word-level AND")
    return saw_word_and


def check_cvfpu_datapath(messages: list[str]) -> bool:
    """The start pin is named by instance id (its operators are anonymous):
    its cone must still be the product's path into the adder, with the
    multiplier and the adder classified as such."""
    kinds = {occurrence.get("primitive_type")
             for net in start_trace(messages).get("equipotentials", [])
             for occurrence in net.get("occurrences", [])}
    missing = sorted({"mul", "add"} - kinds)
    if missing:
        print(f"cvfpu: start trace has no {', '.join(missing)}: did its start pin's id change?")
    return not missing


def walk_tour(page, design: str) -> bool:
    """The tour opened by itself on this first visit: click Next through
    it, then Done, which closes it."""
    card = page.locator("#naja-tour")
    try:
        card.wait_for(state="visible", timeout=10000)
        steps = 0
        while True:
            steps += 1
            if steps > 30:
                raise RuntimeError("the tour doesn't end")
            done = card.get_by_role("button", name="Done")
            if done.count():
                done.click()
                break
            card.get_by_role("button", name="Next").click()
        card.wait_for(state="detached", timeout=2000)
    except Exception as error:  # Playwright's timeouts, or the above
        print(f"{design}: tour: {error}")
        return False
    return True


def check_phone(browser, base_url: str) -> bool:
    """On a touch-only device, the viewer page says it needs a mouse and
    the landing page points at the video."""
    context = browser.new_context(viewport={"width": 390, "height": 844},
                                  has_touch=True, is_mobile=True)
    page = context.new_page()
    ok = True
    try:
        page.goto(f"{base_url}/")
        ok &= page.locator(".touch").is_visible()
        page.goto(f"{base_url}/viewer.html?design={next(iter(EXPECTED_TOPS))}")
        page.locator("#naja-touch").wait_for(state="visible", timeout=10000)
        ok &= page.locator("#naja-tour").count() == 0
        # The viewer is held back until "Try anyway", then loads the design.
        page.wait_for_timeout(1000)
        ok &= not page.evaluate("performance.getEntriesByType('resource')"
                                ".some(e => e.name.endsWith('.wasm'))")
        page.get_by_role("button", name="Try anyway").click()
        page.locator("#loading").wait_for(state="hidden", timeout=LOAD_TIMEOUT_S * 1000)
    except Exception as error:
        print(f"phone: {error}")
        ok = False
    context.close()
    print(f"phone: {'ok' if ok else 'FAILED'}")
    return bool(ok)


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
    page.add_init_script(COLLECT_MESSAGES)
    messages = []

    def received():
        # Only what arrived since the last call: the replies can be large.
        try:
            messages.extend(page.evaluate("window.najaMessages.splice(0)"))
        except Exception:  # the page is navigating or gone
            pass
        return messages

    page.on("console", on_console)
    page.on("pageerror", on_page_error)
    start = time.monotonic()
    page.goto(f"{base_url}/viewer.html?design={design}")
    # "(explicit)" when the page names the top (SystemVerilog, VHDL).
    loaded = re.compile(r"^Top design(?: \(explicit\))?: " + re.escape(top) + r"$")
    ok = False
    while not errors and time.monotonic() - start < LOAD_TIMEOUT_S:
        if any(line.startswith(LOADED) for line in lines) and any(
                loaded.match(line) for line in lines) and start_nets(received()):
            # A few frames more: drawing the design must not fail either.
            page.wait_for_timeout(2000)
            ok = not errors and walk_tour(page, design)
            if design == "ibex":
                ok = check_ibex_word_gates(messages) and ok
            if design == "cvfpu":
                ok = check_cvfpu_datapath(messages) and ok
            break
        page.wait_for_timeout(250)
    elapsed = time.monotonic() - start
    received()
    page.close()
    status = "ok" if ok else "FAILED"
    print(f"{design}: {status} in {elapsed:.1f} s (expected top {top}, "
          f"start trace of {start_nets(messages)} nets)")
    if not ok:
        for line in lines:
            print(f"  {line}")
    return ok


def check_waves(browser, base_url: str, design: str, top: str) -> bool:
    """The waveform page. The canvases can't be queried, so the places
    clicked are where this window size draws them."""
    errors = []
    page = browser.new_page(viewport={"width": 1600, "height": 1000})
    page.add_init_script(COLLECT_MESSAGES)
    page.on("console", lambda m: errors.append(m.text) if m.type == "error" and
            not m.location.get("url", "").endswith("favicon.ico") else None)
    page.on("pageerror", lambda error: errors.append(str(error)))

    def wait_status(pattern: str) -> None:
        page.wait_for_function(
            "p => new RegExp(p).test(document.getElementById('status').textContent)",
            arg=pattern, timeout=30000)

    def replies(kind: str) -> list[dict]:
        viewer = next(f for f in page.frames if "/viewer.html" in f.url)
        found = [json.loads(m) for m in viewer.evaluate("window.najaMessages")
                 if f'"response":"{kind}"' in m]
        return found

    start = time.monotonic()
    ok = False
    step = "loading"
    try:
        page.goto(f"{base_url}/waves/?design={design}")
        wait_status("^Move the waveform cursor")
        page.wait_for_timeout(2000)  # the first frames drawn
        if replies("root_response")[0]["root"].get("model_name", top) != top:
            raise RuntimeError("wrong top")
        step = "moving the waveform cursor"
        before = page.locator("#time").inner_text()
        box = page.locator("#waves").bounding_box()
        page.mouse.click(box["x"] + box["width"] * 0.7, box["y"] + box["height"] * 0.5)
        page.wait_for_function("t => document.getElementById('time').textContent !== t",
                               arg=before, timeout=10000)
        now = page.locator("#time").inner_text().split()[0]
        page.wait_for_timeout(500)
        if replies("signal_values_response")[-1]["time"] != now:
            raise RuntimeError("the schematic didn't get the cursor's values")
        step = "clicking a wire of the top sheet"
        page.mouse.click(779, 450)
        wait_status(r"^Selected hello_tb\.serv_rf_top\.waddr$")
        step = "opening the CPU"
        page.mouse.click(991, 209)
        page.wait_for_timeout(2000)
        if not any(r.get("contents") for r in replies("instance_view_response")):
            raise RuntimeError("it didn't open")
        step = "clicking a wire inside the CPU"
        page.mouse.click(880, 326)
        wait_status(r"^Selected hello_tb\.serv_rf_top\.cpu\.")
        ok = not errors
    except Exception as error:  # Playwright's timeouts, or the above
        print(f"{design}: {step}: {error} (status: {page.locator('#status').inner_text()})")
    page.close()
    print(f"{design}: {'ok' if ok else 'FAILED'} in {time.monotonic() - start:.1f} s (waveform page)")
    for error in errors:
        print(f"  {error}")
    return ok


def check_vscode_sample(archive: Path) -> bool:
    """The files its settings and file list name are there, and the signals
    of its VaporView session in the trace."""
    with zipfile.ZipFile(archive) as sample:
        names = {name.removeprefix("serv-vscode/") for name in sample.namelist()}

        def read(name: str) -> str:
            return sample.read(f"serv-vscode/{name}").decode()

        files = json.loads(read(".vscode/settings.json"))["najaSchematic.files"]
        wanted = {"README.md", "NOTICE.txt", "LICENSE", "hello_tb.v", *files}
        for name in files:
            wanted.update(read(name).split())
        missing = sorted(wanted - names)
        # The trace's variables, by their full names.
        scopes, variables = [], set()
        for line in read("hello.vcd").split("$enddefinitions")[0].splitlines():
            words = line.split()
            if words[:1] == ["$scope"]:
                scopes.append(words[2])
            elif words[:1] == ["$upscope"]:
                scopes.pop()
            elif words[:1] == ["$var"]:
                variables.add((*scopes, words[4].split("[")[0]))
        signals = {(*row["scopePath"], row["name"])
                   for row in json.loads(read("hello.json"))["displayedSignals"]}
        missing += sorted(".".join(signal) for signal in signals - variables)
    print(f"{archive.name}: {'FAILED, no ' + ', '.join(missing) if missing else 'ok'}")
    return not missing


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    site_dir = Path(argv[1])
    demo_js = (site_dir / "demo.js").read_text(encoding="utf-8")
    designs = re.findall(r"^  (\w+): \{", demo_js, re.MULTILINE)
    if sorted(designs) != sorted([*EXPECTED_TOPS, *WAVES]):
        print(f"demo.js lists {json.dumps(designs)}, this check expects "
              f"{json.dumps(sorted([*EXPECTED_TOPS, *WAVES]))}: update EXPECTED_TOPS or WAVES",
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
                       for design in EXPECTED_TOPS]
            results += [check_waves(browser, base_url, design, top) for design, top in WAVES.items()]
            results.append(check_phone(browser, base_url))
            results.append(check_vscode_sample(site_dir / "serv-vscode.zip"))
            browser.close()
    finally:
        server.shutdown()
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
