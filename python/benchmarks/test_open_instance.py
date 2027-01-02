"""Benchmarks of the Python host: the replies to requests whose cost grows
with the pins of the boxes they list, on a netlist built here. Measured by
CodSpeed (.github/workflows/codspeed.yml, bench/README.md); run with plain
pytest, they only check that the replies are right.

The module is a pipeline of STAGES boxes, each passing a wide bus to the
next, the first also driving a second bus every later one reads: few
instances, thousands of pins. An entry of the reply describes one pin, so a
host scanning its cell's pins for each makes the cost the square of a bus's
width: more than 8 times between the two widths.
"""
import pytest
from najaeda import naja

from naja_schematic import protocol

STAGES = 5


def _stage(library, bits):
    direction = naja.SNLTerm.Direction
    design = naja.SNLDesign.create(library, "stage")
    naja.SNLScalarTerm.create(design, direction.Input, "clk")
    for name, way in (("d", direction.Input), ("cfg_i", direction.Input),
                      ("q", direction.Output), ("cfg_o", direction.Output)):
        naja.SNLBusTerm.create(design, way, bits - 1, 0, name)
    return design


def _connect(net, *pins):
    for instance, term, bit in pins:
        bit_term = instance.getModel().getBusTerm(term).getBusTermBit(bit)
        instance.getInstTerm(bit_term).setNet(net)


@pytest.fixture(params=[128, 1024])
def opened(request):
    """(bits, instance id) of the module to open, in a fresh universe."""
    bits = request.param
    if naja.NLUniverse.get() is not None:
        naja.NLUniverse.get().destroy()
    universe = naja.NLUniverse.create()
    db = naja.NLDB.create(universe)
    library = naja.NLLibrary.create(db, "work")
    stage = _stage(library, bits)
    module = naja.SNLDesign.create(library, "mod")
    stages = [naja.SNLInstance.create(module, stage, f"u_stage{i}") for i in range(STAGES)]
    clock = naja.SNLScalarNet.create(module, "clk")
    for instance in stages:
        instance.getInstTerm(stage.getScalarTerm("clk")).setNet(clock)
    config = naja.SNLBusNet.create(module, bits - 1, 0, "cfg")
    for bit in range(bits):
        _connect(config.getBit(bit), (stages[0], "cfg_o", bit),
                 *((reader, "cfg_i", bit) for reader in stages[1:]))
    for i, (driver, reader) in enumerate(zip(stages, stages[1:])):
        data = naja.SNLBusNet.create(module, bits - 1, 0, f"q{i}")
        for bit in range(bits):
            _connect(data.getBit(bit), (driver, "q", bit), (reader, "d", bit))
    top = naja.SNLDesign.create(library, "top")
    instance = naja.SNLInstance.create(top, module, "u_mod")
    universe.setTopDesign(top)
    yield bits, instance.getID()
    naja.NLUniverse.get().destroy()


def test_open_instance(benchmark, opened):
    """The reply to a box's "+" (load_instance_view)."""
    bits, instance_id = opened
    request = {"request": "load_instance_view", "id_path": [instance_id]}
    reply, = benchmark(protocol.handle_request, request)
    # Each stage's bus, the configuration bus and the clock.
    assert reply["contents"] and len(reply["nets"]) == STAGES * bits + 1


def test_resolve_instance(benchmark, opened):
    """The reply listing every pin of one box (resolve_instance)."""
    bits, instance_id = opened
    request = {"request": "resolve_instance", "id_path": [instance_id, 0]}
    reply, = benchmark(protocol.handle_request, request)
    assert reply["found"] and len(reply["instance"]["terms"]) == 4 * bits + 1
