"""search_instances: instances found by name or model in the whole hierarchy.

The request/reply cases live in tests/data/search_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers.
"""
import json

import pytest
from najaeda import naja

from naja_schematic.protocol import handle_request
from protocol_cases import build_design, check_case, load_spec, substitute

SPEC = load_spec("search_protocol_cases.json")


@pytest.fixture(scope="module")
def designs(top):
    # NLUniverse is process-global: build next to the session's design and
    # make it the top design for this module only.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    built = build_design(SPEC["design"])
    u.setTopDesign(built[SPEC["design"]["top"]])
    yield built
    u.setTopDesign(previous)
    # Leave the universe with one design DB, as the review tests expect.
    built[SPEC["design"]["top"]].getDB().destroy()


@pytest.mark.parametrize("case", SPEC["cases"], ids=[c["name"] for c in SPEC["cases"]])
def test_shared_protocol_case(designs, case):
    replies = handle_request(substitute(case["request"], designs))
    # Through JSON, like the wire, so both sides compare the same thing.
    check_case(case, json.loads(json.dumps(replies)))
