"""Gates with inverted inputs: an AND/NAND/OR/NOR naja models with some
inputs inverted is sent as that gate, in the form its Liberty function is
written in, its inverted inputs flagged "inverted" (the bubbles).

The request/reply cases live in tests/data/gate_polarity_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers.
"""
import json

import pytest
from najaeda import naja

from naja_schematic import protocol
from naja_schematic.protocol import handle_request
from protocol_cases import CASES_DIR, check_case, load_spec, load_verilog_design, substitute

SPEC = load_spec("gate_polarity_protocol_cases.json")
ROOT = str(CASES_DIR / SPEC["source_root"])


@pytest.fixture(scope="module")
def gates(top):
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
def test_shared_protocol_case(gates, case):
    replies = handle_request(substitute(case["request"], gates))
    # Through JSON, like the wire, so both sides compare the same thing.
    check_case(case, json.loads(json.dumps(replies)))


def test_the_gate_comes_from_naja_not_from_the_strict_checks(gates):
    # !(!A*!B) is an OR by its truth table: only naja's recorded form makes
    # it a NAND, so the strict isOr() must not be asked first.
    model = gates["G2"]
    assert model.isOr()
    assert protocol.get_primitive_type(model) == "nand"


def test_flag_is_only_sent_when_set(gates):
    a, b, y = (gates["G0"].getScalarTerm(name) for name in ("A", "B", "Y"))
    assert protocol.with_clock({}, a)["inverted"] is True
    assert "inverted" not in protocol.with_clock({}, b)
    assert "inverted" not in protocol.with_clock({}, y)
