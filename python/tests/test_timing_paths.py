"""Timing paths: trace_path, the nets a path runs through, and the hosts'
timing_paths() (docs/timing_paths.md).

The request/reply cases live in tests/data/timing_path_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers.
"""
import json
import os
import re

import pytest
from najaeda import naja

import naja_schematic
from naja_schematic import render, timing_paths_response
from naja_schematic.protocol import handle_request
from naja_schematic.session import ViewerSession
from protocol_cases import CASES_DIR, check_case, load_spec, load_verilog_design, substitute

SPEC = load_spec("timing_path_protocol_cases.json")


@pytest.fixture(scope="module")
def designs(top):
    # NLUniverse is process-global: load next to the session's design and
    # make it the top design for this module only.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    loaded = load_verilog_design(SPEC["design"], CASES_DIR / SPEC["source_root"])
    u.setTopDesign(loaded[SPEC["design"]["top"]])
    yield loaded
    u.setTopDesign(previous)
    # Leave the universe with one design DB, as the review tests expect.
    loaded[SPEC["design"]["top"]].getDB().destroy()


@pytest.mark.parametrize("case", SPEC["cases"], ids=[c["name"] for c in SPEC["cases"]])
def test_shared_protocol_case(designs, case):
    replies = handle_request(substitute(case["request"], designs))
    # Through JSON, like the wire, so both sides compare the same thing.
    check_case(case, json.loads(json.dumps(replies)))


def pins(*names):
    return [{"points": list(names)}]


LINE = ("r0/Q", "u_s/g\\/1/A", "u_s/g\\/1/Y", "u_n/A")


def root_load(session):
    return [json.loads(m) for m in session.answer(json.dumps({"request": "load_root"}))]


def test_paths_are_resolved_by_the_host(designs):
    message = timing_paths_response({"unit": "ns", "source": "engine", "separator": ".", "paths": [
        {"slack": -0.1, "group": "clk", "points": [
            {"pin": "u_n.Y", "arrival": 0.5, "edge": "rise"}, "u_v.A",
            {"path": ["r1"], "terminal": "D", "delay": 0.25}]}]})
    assert message == {
        "response": "timing_paths_response", "unit": "ns", "source": "engine", "show": 0,
        "paths": [{"group": "clk", "slack": -0.1, "points": [
            {"id_path": [2], "path": ["u_n"], "term_id": 2, "terminal": "Y", "edge": "rise",
             "arrival": 0.5},
            {"id_path": [3], "path": ["u_v"], "term_id": 0, "terminal": "A"},
            {"id_path": [4], "path": ["r1"], "term_id": 1, "terminal": "D", "delay": 0.25}]}]}


@pytest.mark.parametrize("paths, error", [
    (pins("r0/Q", "u_x/A"), "path 1, point 2: no pin u_x/A in the design"),
    ([{"points": []}], "path 1: no points"),
    ([{"slack": 1}], "path 1: no points"),
    ([{"points": [3]}], "path 1, point 1: expected a pin"),
    ([{"points": ["a"], "slack": float("inf")}], "path 1: slack is not a number"),
    ([{"points": [{"pin": "a", "arrival": "1"}]}], "path 1, point 1: arrival is not a number"),
    ({"unit": "ns"}, "expected a list of paths"),
])
def test_a_bad_path_is_refused(designs, paths, error):
    with pytest.raises(ValueError, match=error):
        timing_paths_response(paths)


def test_the_path_to_draw(designs):
    two = pins("a") + pins("clk")
    assert timing_paths_response(two)["show"] == 0
    assert timing_paths_response(two, 1)["show"] == 1
    assert timing_paths_response({"paths": two, "show": 1})["show"] == 1
    assert timing_paths_response(two, None)["show"] is None
    assert timing_paths_response([])["show"] is None
    for bad in (2, -1, True, "0"):
        with pytest.raises(ValueError, match="no timing path"):
            timing_paths_response(two, bad)


def test_a_session_sends_its_paths_again_after_a_reload(designs):
    sent = []
    session = ViewerSession(push=lambda m: sent.append(json.loads(m)))
    session.show_instance(["u_n"])
    session.timing_paths(pins(*LINE))
    assert sent[-1]["response"] == "timing_paths_response"
    # The path replaced the focus.
    assert [m["response"] for m in root_load(session)] == ["root_response", "timing_paths_response"]
    # A net is added to the path; an instance replaces it, the paths staying listed.
    session.show_net(("u_v", "Y"))
    assert [m["response"] for m in root_load(session)][1:] == ["timing_paths_response", "show_net"]
    session.show_instance(["u_n"])
    after = root_load(session)[1:]
    assert [m["response"] for m in after] == ["timing_paths_response", "focus_instance"]
    assert after[0]["show"] is None and len(after[0]["paths"]) == 1
    # They name the old design.
    session.design_changed()
    assert [m["response"] for m in root_load(session)] == ["root_response"]
    session.design_changed(timing=pins("a", "q[1]"))
    assert root_load(session)[1]["show"] == 0


def test_a_refused_path_leaves_the_session_as_it_was(designs):
    session = ViewerSession(timing=pins("a"))
    with pytest.raises(ValueError):
        session.timing_paths(pins("nope"))
    assert root_load(session)[1]["paths"][0]["points"][0]["terminal"] == "a"


def _have_renderer():
    try:
        render.renderer_path()
        return True
    except naja_schematic.RenderError:
        return False


needs_renderer = pytest.mark.skipif(
    not _have_renderer() and os.environ.get("NAJA_SCHEMATIC_REQUIRE_RENDER") != "1",
    reason="no naja-schematic-render (set NAJA_SCHEMATIC_RENDER)")


def net_names(svg):
    return re.findall(r'<g class="net" data-net="([^"]*)"', svg)


@needs_renderer
def test_a_path_is_exported_with_its_delays(designs):
    document = json.loads((CASES_DIR / "timing_path" / "paths.json").read_text())
    svg = naja_schematic.export_svg(timing=document, legend=True)
    # One wire per net, the module's two sides apart; nothing off the path.
    assert sorted(net_names(svg)) == ["b[1]", "i", "o", "w0", "w1", "w2"]
    texts = re.findall(r"<text[^>]*>([^<]*)</text>", svg)
    for label in ("+0.200 ns", "+0.080 ns", "+0.400 ns", "+0.060 ns"):
        assert texts.count(label) == 1, label   # at the driver only, and not in the legend
    assert "r0 -&gt; r1" in texts
    other = naja_schematic.export_svg(timing=document, timing_path=1)
    assert net_names(other) == ["a"] and "u_n" not in other
    added = naja_schematic.export_svg(instances=[["u_o"]], timing=document, timing_path=1)
    assert 'data-path="u_o"' in added and net_names(added) == ["a"]
    with pytest.raises(ValueError, match="no timing path"):
        naja_schematic.export_svg(timing=document, timing_path=2)
    with pytest.raises(naja_schematic.RenderError, match="no timing paths"):
        naja_schematic.export_svg(timing=[])
