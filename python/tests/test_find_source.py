"""find_source: what lines of a source file became in the design.

The request/reply cases live in tests/data/find_source_protocol_cases.json,
shared with tests/provider/LocalSNLProviderProtocolTest.cpp, so protocol.py
and LocalSNLProvider are held to the same answers. test_source_references.py
has more, on a gate-level netlist and its RTL.
"""
import json
import os
import shutil
import time

import pytest
from najaeda import naja

from naja_schematic import protocol
from naja_schematic.protocol import handle_request
from protocol_cases import CASES_DIR, check_case, load_spec, load_verilog_design

SPEC = load_spec("find_source_protocol_cases.json")
ROOT = str(CASES_DIR / SPEC["source_root"])
PATHS = protocol.SourcePaths((ROOT,))


@pytest.fixture(scope="module", autouse=True)
def design(top):
    # As in test_search.py.
    u = naja.NLUniverse.get()
    previous = u.getTopDesign()
    built = load_verilog_design(SPEC["design"], ROOT)
    u.setTopDesign(built["top"])
    yield
    u.setTopDesign(previous)
    built["top"].getDB().destroy()


def find(line, file="design.sv", paths=PATHS, **request):
    (reply,) = handle_request({"request": "find_source", "file": file, "line": line, **request}, paths)
    return json.loads(json.dumps(reply))


@pytest.mark.parametrize("case", SPEC["cases"], ids=[c["name"] for c in SPEC["cases"]])
def test_shared_protocol_case(case):
    check_case(case, json.loads(json.dumps(handle_request(case["request"], PATHS))))


def test_the_wires_between_what_was_found():
    nets = find(8)["nets"]
    assert len(nets) == 16  # ~b to the and: 8 bits, in both instances
    for net in nets:
        source, sink = sorted(net["occurrences"], key=lambda o: o["path"][-1][1])
        assert source["path"][-1][2] == "naja_bitwise_not__n1_w8"
        assert sink["path"][-1][2] == "naja_bitwise_and__n2_w8"
        assert source["path"][:-1] == sink["path"][:-1] and net["terms"] == []


def test_a_declared_net_comes_whole():
    reply = find(3)  # sum
    assert (reply["kind"], reply["total"], len(reply["nets"])) == ("net", 2, 16)
    assert all(len(net["occurrences"]) == 2 for net in reply["nets"])  # add, mux
    assert len(find(11)["nets"]) == 27  # the top's ports: 1 + 1 + 8 + 8 + 8 + 1


def test_only_the_first_instances_are_sent(monkeypatch):
    monkeypatch.setattr(protocol, "MAX_FOUND_OBJECTS", 3)
    reply = find(8)
    assert (reply["total"], len(reply["instances"])) == (4, 3)


def test_a_file_is_known_by_what_it_is_not_its_path(tmp_path):
    absolute = os.path.join(ROOT, "design.sv")
    assert find(4, absolute)["total"] == 2
    link = tmp_path / "link.sv"
    try:
        link.symlink_to(absolute)
    except OSError:
        pytest.skip("no symbolic links here")
    assert find(4, str(link))["total"] == 2


def test_a_file_changed_since_the_load_is_stale(tmp_path):
    shutil.copy(os.path.join(ROOT, "design.sv"), tmp_path)
    paths = protocol.SourcePaths((str(tmp_path),), (), time.time() + 60)
    assert find(4, paths=paths)["stale"] is False
    os.utime(tmp_path / "design.sv", (time.time() + 120,) * 2)
    assert find(4, paths=paths)["stale"] is True
