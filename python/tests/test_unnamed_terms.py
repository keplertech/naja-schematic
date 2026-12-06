"""Unnamed terms and nets, addressed by id: naja's gates for operators
(and_2, or_2, ...) have unnamed terms, so a pin of theirs can only be named
by its term id.

The request/reply cases live in tests/data/unnamed_term_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers.
"""
import json

import pytest
from najaeda import naja

from naja_schematic import protocol, render
from naja_schematic.protocol import handle_request
from protocol_cases import build_design, check_case, load_spec, substitute

SPEC = load_spec("unnamed_term_protocol_cases.json")


@pytest.fixture(scope="module")
def unnamed(top):
    # NLUniverse is process-global: build next to the session's design and
    # make it the top design for this module only.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    designs = build_design(SPEC["design"])
    u.setTopDesign(designs[SPEC["design"]["top"]])
    yield designs
    u.setTopDesign(previous)
    # Leave the universe with one design DB, as the review tests expect.
    designs[SPEC["design"]["top"]].getDB().destroy()


@pytest.mark.parametrize("case", SPEC["cases"], ids=[c["name"] for c in SPEC["cases"]])
def test_shared_protocol_case(unnamed, case):
    replies = handle_request(substitute(case["request"], unnamed))
    # Through JSON, like the wire, so both sides compare the same thing.
    check_case(case, json.loads(json.dumps(replies)))


def test_render_pin_by_term_id_in_text(unnamed):
    # u_or's output, the unnamed term with id 2.
    assert render.parse_pin_arg("u_or:#2") == ((0,), 2, None)


def test_render_pin_by_term_id_in_json(unnamed):
    assert render.parse_pin_arg('{"id_path": [1], "term_id": 0}') == ((1,), 0, None)


def test_render_pin_by_unknown_term_id_is_an_error(unnamed):
    with pytest.raises(ValueError, match="no term with id 9"):
        render.parse_pin_arg('{"id_path": [0], "term_id": 9}')
    with pytest.raises(ValueError):
        render.parse_pin_arg("u_or:#9")


def test_render_pin_by_name_still_works(unnamed):
    assert render.parse_pin_arg("y") == ((), 2, None)


def test_diagnosis_item_by_term_id_passes_through(unnamed):
    item = {"kind": "net", "id_path": [0], "term_id": 2, "severity": "error",
            "message": "not equivalent"}
    assert protocol.diagnosis_response([item])["items"] == [item]
