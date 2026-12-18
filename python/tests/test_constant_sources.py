"""Nets driven by structural constants (1'b0, 1'b1, 1'bx, 1'bz): the host
says so ("constant", "constant_sources"), and the viewer draws the constant
as the net's driver.

The request/reply cases live in tests/data/constant_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers. The exports below run the
real headless renderer on the same design (skipped without one, unless
NAJA_SCHEMATIC_REQUIRE_RENDER=1).
"""
import json
import re
import xml.etree.ElementTree as ET

import pytest
from najaeda import naja

from naja_schematic import SignalTrace, export_svg
from naja_schematic.protocol import handle_request
from naja_schematic.session import ViewerSession
from protocol_cases import CASES_DIR, check_case, load_spec, load_verilog_design, substitute
from test_render import needs_renderer

SPEC = load_spec("constant_protocol_cases.json")
INLINE_SPEC = load_spec("inline_constant_protocol_cases.json")
SVG = "{http://www.w3.org/2000/svg}"


@pytest.fixture(scope="module")
def designs(top):
    yield from _loaded_designs(SPEC)


@pytest.fixture
def inline_designs(top):
    yield from _loaded_designs(INLINE_SPEC)


def _loaded_designs(spec):
    # NLUniverse is process-global: load next to the session's design and
    # make it the top design for this module only.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    loaded = load_verilog_design(spec["design"], CASES_DIR / spec["source_root"])
    top_design = loaded[spec["design"]["top"]]
    u.setTopDesign(top_design)
    yield loaded
    u.setTopDesign(previous)
    top_design.getDB().destroy()


@pytest.mark.parametrize(("spec", "fixture"), [(SPEC, "designs"), (INLINE_SPEC, "inline_designs")],
                         ids=["named", "inline"])
def test_shared_protocol_cases(spec, fixture, request):
    loaded = request.getfixturevalue(fixture)
    for case in spec["cases"]:
        replies = handle_request(substitute(case["request"], loaded))
        try:
            check_case(case, json.loads(json.dumps(replies)))
        except AssertionError as error:
            raise AssertionError(f"{case['name']}: {error}") from None


def test_a_sampled_zero_is_not_a_structural_constant(designs):
    # A captured 0 on an ordinary net is a value annotation; the net it's on
    # stays one a cell drives, with no constant.
    trace = SignalTrace({"d": {"width": 1, "changes": [(0, "0")]}},
                        [{"signal": "d", "target": (["drv"], "Y")}])
    [item] = trace.response(0)["items"]
    assert item["value"] == "0"
    assert "constant" not in item
    session = ViewerSession()
    session.attach_trace(trace, time=0)
    [reply] = [json.loads(m) for m in session.answer(json.dumps(
        {"request": "load_equipotential", "path": [17], "term_id": 0}))]
    assert reply["response"] == "equipotential_response"
    assert "constant" not in reply and "constant_sources" not in reply


# --- Real headless exports ---------------------------------------------------

def _groups(svg, cls):
    root = ET.fromstring(svg)
    return [g for g in root.iter(SVG + "g") if g.get("class") == cls]


def _points(group):
    # Every point a group's drawing passes through.
    pts = set()
    for el in group.iter():
        tag = el.tag[len(SVG):]
        if tag == "line":
            pts.add((float(el.get("x1")), float(el.get("y1"))))
            pts.add((float(el.get("x2")), float(el.get("y2"))))
        elif tag in ("polygon", "polyline"):
            pts |= _polygon_points(el)
        elif tag == "rect":
            x, y = float(el.get("x")), float(el.get("y"))
            pts |= {(x, y), (x + float(el.get("width")), y + float(el.get("height")))}
    return pts


def _polygon_points(el):
    return {(float(x), float(y)) for x, y in re.findall(r"(-?[\d.]+),(-?[\d.]+)", el.get("points"))}


def _wire_points(group):
    return {p for el in group.iter(SVG + "line")
            for p in ((float(el.get("x1")), float(el.get("y1"))),
                      (float(el.get("x2")), float(el.get("y2"))))}


def _lines(group):
    return [tuple(float(el.get(k)) for k in ("x1", "y1", "x2", "y2")) for el in group.iter(SVG + "line")]


def _tip(constant):
    # Its output pin, where its wire starts: the body end of the pin lead,
    # the line reaching furthest right.
    x1, y1, x2, y2 = max(_lines(constant), key=lambda l: max(l[0], l[2]))
    return (x1, y1) if x1 < x2 else (x2, y2)


def _bars(constant):
    # The horizontal strokes off the output's level: a ground symbol has
    # three, a supply one.
    y = _tip(constant)[1]
    return [l for l in _lines(constant) if l[1] == l[3] and l[1] != y]


def _pin_end(instance):
    # An instance's (only) input pin, where a wire reaches it: the box-edge
    # end of the horizontal lead sticking out of its left side.
    [box] = list(instance.iter(SVG + "rect"))[:1]
    left = float(box.get("x"))
    ends = set()
    for el in instance.iter(SVG + "line"):
        x1, y1, x2, y2 = (float(el.get(k)) for k in ("x1", "y1", "x2", "y2"))
        if y1 == y2 and min(x1, x2) < left == max(x1, x2):
            ends.add((left, y1))
    [end] = ends
    return end


def _instance(svg, name):
    [g] = [g for g in _groups(svg, "instance") if g.get("data-path") == name]
    return g


@needs_renderer
def test_export_draws_the_zero_driving_the_inverter(designs):
    svg = export_svg(nets=[(["inv0"], "A")])
    [constant] = _groups(svg, "constant")
    assert constant.get("data-value") == "0"
    assert constant.get("data-scope") == ""
    # Drawn as a tie cell's ground: three bars, no text.
    assert len(_bars(constant)) == 3
    assert list(constant.iter(SVG + "text")) == []
    assert list(constant.iter(SVG + "polygon")) == []
    # One net, driven by the constant, wired from its tip to both sinks of
    # the 0 net: inv0.A and rb0.A (m[0] is tied to the same 0).
    [net] = _groups(svg, "net")
    assert net.get("data-driver") == "1'b0" and net.get("data-constant") == "0"
    wire = _wire_points(net)
    assert _tip(constant) in wire
    for sink in ("inv0", "rb0"):
        assert _pin_end(_instance(svg, sink)) in wire, sink


@needs_renderer
def test_export_draws_one_source_for_several_sinks(designs):
    svg = export_svg(nets=[(["r1"], "A")])
    [constant] = _groups(svg, "constant")
    assert constant.get("data-value") == "1"
    # Drawn as a tie cell's supply: one bar, no text.
    assert len(_bars(constant)) == 1
    assert list(constant.iter(SVG + "text")) == []
    [net] = _groups(svg, "net")
    wire = _wire_points(net)
    assert _tip(constant) in wire
    for sink in ("r1", "r2", "rb1"):
        assert _pin_end(_instance(svg, sink)) in wire, sink


@needs_renderer
def test_export_keeps_x_and_z_apart_from_an_undriven_net(designs):
    svg = export_svg(nets=[(["rx"], "A"), (["rz"], "A"), (["ru"], "A")])
    values = sorted(g.get("data-value") for g in _groups(svg, "constant"))
    assert values == ["x", "z"]
    # No symbol for X or Z: a tag holding the letter.
    for g in _groups(svg, "constant"):
        assert [t.text for t in g.iter(SVG + "text")] == [g.get("data-value").upper()]
        assert len(list(g.iter(SVG + "polygon"))) > 0
    # ru.A: nothing drives it. No constant reaches it; it keeps its pin
    # alone (no wire of a constant-driven net ends there).
    ru = _pin_end(_instance(svg, "ru"))
    for net in _groups(svg, "net"):
        assert ru not in _wire_points(net) or net.get("data-constant") is None


@needs_renderer
def test_export_of_an_ordinary_net_has_no_constant(designs):
    svg = export_svg(nets=[(["rd"], "A")])
    assert _groups(svg, "constant") == []
    assert all(n.get("data-constant") is None for n in _groups(svg, "net"))


@needs_renderer
def test_export_draws_a_constant_in_its_module(designs):
    svg = export_svg(nets=[(["rs"], "A")])
    [constant] = _groups(svg, "constant")
    assert constant.get("data-value") == "1"
    assert constant.get("data-scope") == "ts"
    # Inside ts's frame.
    [frame] = [g for g in _groups(svg, "module") if g.get("data-path") == "ts"]
    xs = [p[0] for p in _points(frame)]
    ys = [p[1] for p in _points(frame)]
    for x, y in _points(constant):
        assert min(xs) <= x <= max(xs) and min(ys) <= y <= max(ys)
    # The wire leaves ts and reaches rs.A.
    wire = set().union(*(_wire_points(n) for n in _groups(svg, "net")))
    assert _tip(constant) in wire
    assert _pin_end(_instance(svg, "rs")) in wire


@needs_renderer
def test_a_sampled_zero_draws_no_constant(designs):
    trace = SignalTrace({"d": {"width": 1, "changes": [(0, "0")]}},
                        [{"signal": "d", "target": (["drv"], "Y"), "label": "d"}])
    svg = export_svg(nets=[(["rd"], "A")], signal_trace=trace, trace_time=0)
    assert "d = 0" in svg  # the overlay still labels it
    assert _groups(svg, "constant") == []


@needs_renderer
def test_inline_literals_get_individual_symbols(inline_designs):
    svg = export_svg(instances=[["one_sink_a"], ["one_sink_b"]])
    for name in ("one_sink_a", "one_sink_b"):
        [marker] = [g for g in _instance(svg, name).iter(SVG + "g") if g.get("class") == "inline-constant"]
        assert marker.get("data-value") == "1"
        tip_x, tip_y = max(_points(marker))
        edge_x, edge_y = _pin_end(_instance(svg, name))
        assert tip_x < edge_x and tip_y == edge_y
        assert any(y1 == tip_y == y2 and {x1, x2} == {tip_x, edge_x}
                   for x1, y1, x2, y2 in _lines(_instance(svg, name)))
    assert _groups(svg, "net") == []
    assert _groups(svg, "constant") == []


@needs_renderer
def test_mixed_constant_keeps_the_named_route_only(inline_designs):
    svg = export_svg(nets=[(["zero_sink"], "A")])
    [source] = _groups(svg, "constant")
    [net] = _groups(svg, "net")
    wire = _wire_points(net)
    assert _tip(source) in wire
    assert _pin_end(_instance(svg, "named_sink")) in wire
    assert _pin_end(_instance(svg, "zero_sink")) not in wire
    assert _groups(svg, "inline-constant")


@needs_renderer
def test_inline_bus_annotations_describe_the_bits(inline_designs):
    svg = export_svg(instances=[["mixed_bus"], ["tied_bus"]])
    markers = {g.get("data-bits"): "".join(g.itertext()).strip() for g in _groups(svg, "inline-constant")}
    assert markers == {"3=x,2=z,1=0": "[3:1]=xz0", "3=1,2=0,1=x,0=z": "10xz"}


@needs_renderer
def test_trace_can_end_at_an_inline_literal(inline_designs):
    svg = export_svg(traces=[(["one_sink_a"], "A")])
    [marker] = _groups(svg, "inline-constant")
    assert marker.get("data-value") == "1"
    assert _groups(svg, "net") == []
    assert _groups(svg, "constant") == []


@needs_renderer
def test_inline_hierarchy_pin_drives_the_route_inside(inline_designs):
    svg = export_svg(nets=[(["nested", "inside_sink"], "A")])
    [frame] = [g for g in _groups(svg, "module") if g.get("data-path") == "nested"]
    [marker] = [g for g in frame.iter(SVG + "g") if g.get("class") == "inline-constant"]
    assert marker.get("data-value") == "1"
    assert _groups(svg, "constant") == []
    [net] = _groups(svg, "net")
    assert _pin_end(_instance(svg, "nested/inside_sink")) in _wire_points(net)
