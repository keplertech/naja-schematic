"""Captured-value sampling, design bindings, session lifetime and real exports."""
import json
import os

import pytest

from naja_schematic import RenderError, SignalTrace, export_png, export_svg, export_svgs, render
from naja_schematic.session import ViewerSession


def trace(bindings=None):
    return SignalTrace({
        "actual": {"width": 1, "changes": [(2, "x"), (5, "1"), (9, "0")]},
        "expected": {"width": 1, "changes": [(2, "0"), (9, "0")]},
    }, bindings if bindings is not None else [
        {"signal": "actual", "reference": "expected", "target": ([], "q"), "label": "state"}])


def test_sampling_is_exact_and_preserves_unavailable_and_four_state():
    data = SignalTrace({"bus": {"width": 4, "msb": 0, "lsb": 3,
                                 "changes": [(10, "x01z"), (2**60, "1100")]}}, [])
    assert data.value_at("bus", 0) is None
    assert data.value_at("bus", 10) == "X01Z"
    assert data.value_at("bus", 10, bit=0) == "X"
    assert data.value_at("bus", 10, bit=3) == "Z"
    assert data.value_at("bus", 2**60-1) == "X01Z"
    assert data.value_at("bus", 2**60) == "1100"
    with pytest.raises(ValueError, match="outside"):
        data.value_at("bus", 0, bit=4)
    for bad in (-1, True, 1.5, "10"):
        with pytest.raises(ValueError, match="time"):
            data.value_at("bus", bad)


@pytest.mark.parametrize("spec", [
    {"width": 0, "changes": []}, {"width": True, "changes": []},
    {"width": 2, "changes": [(1, "1")]}, {"width": 1, "changes": [(1, "?")]},
    {"width": 1, "changes": [(2, "0"), (1, "1")]},
    {"width": 1, "changes": [(1, "0"), (1, "1")]},
    {"width": 2, "msb": 5, "lsb": 0, "changes": []},
])
def test_rejects_malformed_captures(spec):
    with pytest.raises(ValueError):
        SignalTrace({"a": spec}, [])


def test_bindings_resolve_to_the_driver_and_keep_ids(top):
    [item] = trace().response(5)["items"]
    assert item["id_path"] == [1] and item["path"] == ["r"]
    assert item["value"] == "1" and item["reference"] == "0"
    assert item["label"] == "state"
    assert trace().response(2**60)["time"] == str(2**60)
    [changed] = trace().response(9, previous_time=5)["items"]
    assert changed["changed"] and changed["value"] == "0"
    assert trace().response(0)["items"][0]["value"] is None
    with pytest.raises(ValueError, match="same net"):
        trace([{"signal": "actual", "target": ([], "q")},
               {"signal": "actual", "target": (["r"], "Q")}]).response(5)
    with pytest.raises(ValueError):
        trace([{"signal": "actual", "target": (["missing"], "Q")}]).response(5)


def test_bus_bits_follow_declared_indices(top):
    data = SignalTrace({"d": {"width": 2, "changes": [(0, "10")]}}, [
        {"signal": "d", "path": [], "terminal": "d"}])
    items = data.response(0)["items"]
    assert [(i["bit"], i["value"]) for i in items] == [(0, "0"), (1, "1")]
    with pytest.raises(ValueError, match="signal_bit"):
        SignalTrace({"d": {"width": 2, "changes": []}}, [
            {"signal": "d", "target": ([], "q")}]).response(0)
    with pytest.raises(ValueError, match="outside"):
        SignalTrace({"d": {"width": 2, "changes": []}}, [
            {"signal": "d", "target": ([], "q"), "signal_bit": 9}]).response(0)


def test_session_reloads_values_but_design_change_detaches(top):
    sent = []
    session = ViewerSession(push=sent.append)
    session.attach_trace(trace(), time=5)
    session.set_time(9)
    snapshot = json.loads(sent[-1])
    assert snapshot["items"][0]["changed"]
    replies = list(map(json.loads, session.answer('{"request":"load_root"}')))
    assert snapshot in replies
    with pytest.raises(ValueError):
        session.set_time(0.5)
    session.design_changed()
    with pytest.raises(RuntimeError, match="attach"):
        session.set_time(5)
    assert not any(json.loads(r).get("response") == "signal_values_response"
                   for r in session.answer('{"request":"load_root"}'))
    session.attach_trace(trace(), time=5)
    session.attach_trace(None)
    assert json.loads(sent[-1])["items"] == []


def test_failed_attachment_preserves_the_previous_snapshot(top):
    sent = []
    session = ViewerSession(push=sent.append)
    session.attach_trace(trace(), time=5)
    with pytest.raises(ValueError):
        session.attach_trace(trace([{"signal": "actual", "target": (["missing"], "Q")}]))
    session.set_time(9)
    assert json.loads(sent[-1])["items"][0]["value"] == "0"


def test_values_reach_svg_png_and_batch_without_overwriting_styles(top):
    try:
        render.renderer_path()
    except RenderError:
        if os.environ.get("NAJA_SCHEMATIC_REQUIRE_RENDER") != "1":
            pytest.skip("no naja-schematic-render (set NAJA_SCHEMATIC_RENDER)")
    # Actual exports through the native renderer, not string post-processing.
    data = trace()
    svg = export_svg(traces=[([], "q")], signal_trace=data, trace_time=5,
                     style=[{"kind": "net", "target": ([], "q"), "label": "custom"}])
    assert "custom = 1 (ref 0)" in svg
    assert "rgb(230,60,60)" in svg
    png = export_png(traces=[([], "q")], signal_trace=data, trace_time=9)
    assert png.startswith(b"\x89PNG")
    [before, after, plain] = export_svgs([
        {"traces": [([], "q")], "signal_trace": data, "trace_time": 0},
        {"traces": [([], "q")], "signal_trace": data, "trace_time": 2},
        {"traces": [([], "q")]},
    ])
    assert "unavailable" in before and "state = X (ref 0)" in after
    assert "ref 0" not in plain and "unavailable" not in plain


@pytest.mark.parametrize("binding", [
    False,
    {"signal": "missing", "target": ([], "q")},
    {"signal": "actual", "target": ([], "q"), "path": []},
    {"signal": "actual", "reference": "missing", "target": ([], "q")},
    {"signal": "actual", "signal_bit": True, "target": ([], "q")},
])
def test_rejects_ambiguous_or_malformed_bindings(binding):
    with pytest.raises(ValueError):
        trace([binding])


def test_sampling_cannot_replace_a_newer_snapshot(top, monkeypatch):
    sent = []
    session = ViewerSession(push=sent.append)
    data = trace()
    session.attach_trace(data, time=5)
    original = data.response

    def interleaved(time, **kwargs):
        result = original(time, **kwargs)
        monkeypatch.setattr(data, "response", original)
        session.set_time(2)
        return result

    monkeypatch.setattr(data, "response", interleaved)
    with pytest.raises(RuntimeError, match="changed"):
        session.set_time(9)
    assert json.loads(sent[-1])["time"] == "2"
    assert session._signal_time == 2



def test_bindings_accept_live_handles_and_copy_address_containers(top):
    term = top.get_term("q")
    [item] = trace([{"signal": "actual", "target": term}]).response(5)["items"]
    assert item["id_path"] == [1] and item["value"] == "1"
    address = {"signal": "actual", "path": [], "terminal": "q"}
    data = trace([address])
    address["path"].append("missing")
    assert data.response(5)["items"] == trace([{"signal": "actual", "target": term}]).response(5)["items"]
