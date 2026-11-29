"""Unknown cells (modules nothing defines, loaded with unknown designs
allowed) and the pin directions inferred for them from the netlist.

The request/reply cases live in tests/data/unknown_cell_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers.
"""
import json

import pytest
from najaeda import naja

from naja_schematic import protocol
from naja_schematic.protocol import handle_request
from naja_schematic.server import build_arg_parser
from protocol_cases import CASES_DIR, check_case, load_spec, load_verilog_design, substitute

SPEC = load_spec("unknown_cell_protocol_cases.json")

_session = {}  # the session's top design, while unknown_cells' is the top


@pytest.fixture(scope="module")
def unknown_cells(top):
    # NLUniverse is process-global: load next to the session's design and
    # make it the top design for this module only.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    _session["top"] = previous
    designs = load_verilog_design(SPEC["design"], str(CASES_DIR / SPEC["source_root"]))
    u.setTopDesign(designs[SPEC["design"]["top"]])
    protocol.reset_direction_inference()
    yield designs
    u.setTopDesign(previous)
    protocol.reset_direction_inference()


@pytest.mark.parametrize("case", SPEC["cases"], ids=[c["name"] for c in SPEC["cases"]])
def test_shared_protocol_case(unknown_cells, case):
    replies = handle_request(substitute(case["request"], unknown_cells))
    # Through JSON, like the wire, so both sides compare the same thing.
    check_case(case, json.loads(json.dumps(replies)))


def test_inference_is_dropped_on_a_root_load(unknown_cells):
    handle_request({"request": "resolve_instance", "path": ["u0"]})
    assert protocol._inference["decided"] is not None
    handle_request({"request": "load_root"})
    assert protocol._inference["decided"] is None


def test_nothing_is_inferred_without_undefined_pins(unknown_cells):
    # The session's design: every pin has a direction.
    assert protocol.infer_unknown_directions(_session["top"]) == {}


def test_cli_spells_the_opt_in_both_ways():
    parser = build_arg_parser()
    for flag in ("--allow-unknown-designs", "--allow_unknown_designs"):
        assert parser.parse_args(["--verilog", "d.v", flag]).allow_unknown_designs
    assert not parser.parse_args(["--verilog", "d.v"]).allow_unknown_designs
