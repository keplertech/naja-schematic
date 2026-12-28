"""Mux pins ("role": what each does, from the cell's function, whatever the
order of its pins) and half/full adder cells, their complemented outputs
flagged "inverted".

The request/reply cases live in tests/data/mux_adder_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers.
"""
import json

import pytest
from najaeda import naja

from naja_schematic.protocol import handle_request
from protocol_cases import CASES_DIR, check_case, load_spec, load_verilog_design, substitute

SPEC = load_spec("mux_adder_protocol_cases.json")
ROOT = str(CASES_DIR / SPEC["source_root"])


@pytest.fixture(scope="module")
def cells(top):
    # NLUniverse is process-global: build next to the session's design and
    # make it the top design for this module only.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    designs = load_verilog_design(SPEC["design"], ROOT)
    u.setTopDesign(designs[SPEC["design"]["top"]])
    yield designs
    u.setTopDesign(previous)
    # Leave the universe with one design DB, as the review tests expect.
    designs[SPEC["design"]["top"]].getDB().destroy()


@pytest.mark.parametrize("case", SPEC["cases"], ids=[c["name"] for c in SPEC["cases"]])
def test_shared_protocol_case(cells, case):
    replies = handle_request(substitute(case["request"], cells))
    # Through JSON, like the wire, so both sides compare the same thing.
    check_case(case, json.loads(json.dumps(replies)))
