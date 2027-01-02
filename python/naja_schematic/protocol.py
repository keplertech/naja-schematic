"""naja-schematic wire protocol, answered from the live najaeda netlist.

Python side of the request/response protocol the viewer speaks (see
CLAUDE.md, "Wire protocol"); LocalSNLProvider.cpp implements the same
protocol in C++ for the native build -- when changing one side, check the
other. Nothing here knows about transports: see server.py (WebSocket and
stdio) and widget.py (Jupyter/Colab comm channel).
"""
import contextvars
import functools
import gzip
import itertools
import json
import logging
import os
import re
import zlib
from dataclasses import dataclass

from najaeda import naja

log = logging.getLogger("naja_schematic")

# 0.7.29: typed source references (getSourceDeclaration/getSourceOrigins).
# 0.7.31: load_gate_level_verilog/GateLevelVerilogConfig (load_verilog and
# VerilogConfig now warn).
# 0.7.34: word-level operator checks (isAddSub, isMultiply, isShift, isDivMod,
# ...) and loadSystemVerilog's frontend_options; nets by id
# (SNLDesign.getNetByID, SNLNet.getID), for review anchors.
# 0.7.35: content hashes (NLUniverse.getContentHash), review snapshot ids.
# 0.8.1: equipotential graphs (SNLEquipotential keep_graph/getGraph, from
# 0.8.0) with bus-net bits keeping their type.
# 0.8.2: load progress (the loaders' progress= callback, LoadProgress in
# server.py).
# 0.8.3: Liberty cells preloaded for SystemVerilog and VHDL designs (--liberty
# with any design kind).
# 0.8.4: SNLDesign.isUserBlackBox()/isAutoBlackBox() and
# SNLTerm.Direction.Undefined (unknown cells); gates with inverted inputs
# (SNLDesign.getInvertedInputGate, isInvertedInput), in their Liberty-written
# form.
# 0.8.9: word-level bitwise RTL lowering and comparisons, also used by the
# C++ viewer (thirdparty/naja).
# 0.8.14: mux inputs in any pin order (SNLDesign.getMuxInputs), adder cells
# (getAdderCell), unbound VHDL components as black boxes.
# 0.8.15: generics of the VHDL top entity (NLDB.loadVHDL(generics=)).
# 0.8.16: objects by id over the whole unsigned 32-bit range (getInstanceByID,
# getTermByID, getNetByID).
MIN_NAJAEDA_VERSION = (0, 8, 16)  # keep in step with pyproject.toml


def check_najaeda_version():
    version_str = naja.getVersion()
    try:
        version = tuple(int(p) for p in version_str.split("."))
    except ValueError:
        log.warning("Could not parse najaeda version %r; skipping version check", version_str)
        return
    if version < MIN_NAJAEDA_VERSION:
        min_str = ".".join(str(p) for p in MIN_NAJAEDA_VERSION)
        raise RuntimeError(
            f"najaeda {version_str} is too old (need >= {min_str}). "
            f"Upgrade with: pip install -U najaeda"
        )

def get_design_ref(ref_msg):
    if not ref_msg:
        return None
    return (
        ref_msg.get("db_id"),
        ref_msg.get("library_id"),
        ref_msg.get("design_id"),
    )

def get_path(top, instance_ids):
    current = top
    path = []
    naja_path = naja.SNLPath()
    for inst_id in instance_ids:
        instance = current.getInstanceByID(inst_id)
        if not instance:
            return None
        current = instance.getModel()
        naja_path = naja.SNLPath(naja_path, instance)
    return naja_path

def has_visible_primitive_instances(design):
    return any(not instance.getModel().isAssign()
               for instance in design.getPrimitiveInstances())

# Gate/cell function classification, from naja's own modeling of the cell
# (the truth table a Liberty `function` or an NLDB0 gate defines, and its
# sequential model) -- never from its name. A cell naja has no model for is
# "unknown" and draws as the generic box. LocalSNLProvider.cpp's
# getPrimitiveType() mirrors this, same as the rest of the wire protocol.
# The gate checks are only asked of a cell with exactly one output bit: a
# multi-output cell is never drawn as a gate, but a half or full adder is
# recognized. Canonical word-level bitwise gates, muxes and other NLDB0
# operators are recognized at any width.
_SINGLE_INPUT_CHECKS = (
    ("isConst0", "tie0"),
    ("isConst1", "tie1"),
    ("isInv", "inv"),
    ("isBuf", "buf"),
)
_GATE_CHECKS = (
    ("isAnd", "and"),
    ("isNand", "nand"),
    ("isOr", "or"),
    ("isNor", "nor"),
    ("isXor", "xor"),
    ("isXnor", "xnor"),
)

def get_primitive_type(model):
    if model is None:
        return "unknown"
    if model.isAssign():
        return "assign"
    if model.isSequential():
        return "scan_dff" if has_scan_mux(model) else "dff"
    if model.isAddSub():
        return "sub" if model.isSubtract() else "add"
    if model.isMultiply():
        return "mul"
    if model.isShift():
        if not model.isShiftRight():
            return "shl"
        return "ashr" if model.isShiftArithmetic() else "shr"
    if getattr(model, "isCompare", lambda: False)():
        return "eq" if model.isEquality() else "lt"
    if model.isDivMod():
        return "divmod"
    if model.isMux():
        return "mux"
    adder = adder_cell(model)
    if adder is not None:
        return "half_adder" if adder["kind"] == "half" else "full_adder"
    if model.isWordBitwiseGate():
        kind = model.getWordBitwiseGateType()
        return "inv" if kind == "not" else kind
    if output_bit_count(model) != 1:
        return "unknown"
    for check, ptype in _SINGLE_INPUT_CHECKS:
        if getattr(model, check)():
            return ptype
    # AND/NAND/OR/NOR with some inputs inverted (the bubbles: "inverted" on
    # those terms, see with_clock()), in the form the cell's Liberty
    # function was written in when naja recorded one (so !(!A*!B) stays a
    # NAND with two bubbles rather than an OR), else the truth table's
    # fewest-bubbles form. Asked before the strict checks, which would take
    # such a cell's plain equivalent. Two to six inputs; wider gates fall
    # through to the strict checks below.
    gate = model.getInvertedInputGate()
    if gate is not None:
        return gate[0]
    for check, ptype in _GATE_CHECKS:
        if getattr(model, check)():
            return ptype
    return "unknown"

def adder_cell(model):
    # The half or full adder a cell is (both its truth tables together,
    # SNLDesign.getAdderCell()), or None. adderCell() in LocalSNLProvider.cpp.
    return model.getAdderCell() if model.isPrimitive() else None

class _ModelFacts:
    """What a pin's or an occurrence's entry says that depends only on the
    model. Each takes a scan of all the model's pins (or instances), and a
    reply has an entry per pin: found again for each, a module with thousands
    of pins costs their number squared. So each is found once per request, and
    dropped with it (handle_request()): the design may be edited between two
    requests. Mirrors ModelFacts in LocalSNLProvider.cpp."""

    def __init__(self, model):
        self.primitive_type = get_primitive_type(model)
        self.has_instances = (model.hasNonPrimitiveInstances() or
                              has_visible_primitive_instances(model))
        self.bit_term_count = sum(1 for _ in model.getBitTerms())
        # The pins drawn with a bubble: inputs the gate inverts, an adder
        # cell's complemented sum or carry.
        gate = model.getInvertedInputGate()
        self.inverted = {_pin_key(term) for term in gate[1]} if gate is not None else set()
        adder = adder_cell(model)
        if adder is not None:
            for pin in ("sum", "carry"):
                if adder[pin + "_inverted"]:
                    self.inverted.add(_pin_key(adder[pin]))
        # A mux's inputs, as sent in "role": its select, or the data it
        # passes when the select is 0 or 1 -- from the cell's function,
        # whatever the order or names of its pins.
        self.mux_roles = {}
        mux = (model.getMuxInputs()
               if model.isPrimitive() and not model.isSequential() else None)
        if mux is not None:
            select, data0, data1 = mux
            self.mux_roles[_pin_key(select)] = "mux_select"
            for role, bits in (("mux_data0", data0), ("mux_data1", data1)):
                for bit in bits:
                    self.mux_roles.setdefault(_pin_key(bit), role)


def _pin_key(term):
    # A bit term within its model.
    return (term.getID(), term.getBit() if isinstance(term, naja.SNLBusTermBit) else None)


# The facts found for the request being answered ({design key: _ModelFacts}),
# None outside one: nothing is kept then. Per thread: hosts answer on theirs.
_request_facts = contextvars.ContextVar("naja_schematic_model_facts", default=None)


def model_facts(model):
    cache = _request_facts.get()
    if cache is None:
        return _ModelFacts(model)
    key = _design_key(model)
    facts = cache.get(key)
    if facts is None:
        facts = cache[key] = _ModelFacts(model)
    return facts


def mux_pin_role(term):
    # A mux's input pin as sent in "role" (_ModelFacts.mux_roles); None for
    # any other pin. muxPinRole() in LocalSNLProvider.cpp.
    return model_facts(term.getDesign()).mux_roles.get(_pin_key(term))

def is_inverted_pin(term):
    # Whether a pin is drawn with a bubble (_ModelFacts.inverted).
    # isInvertedPin() in LocalSNLProvider.cpp.
    return _pin_key(term) in model_facts(term.getDesign()).inverted

def has_scan_mux(model):
    # A sequential cell with a scan input and a scan enable (naja's term
    # roles, e.g. Liberty's nextstate_type): drawn as a mux feeding the
    # flop. Kept in step with hasScanMux() in LocalSNLProvider.cpp.
    roles = {term_role(term) for term in model.getBitTerms()}
    return {"scan_input", "scan_enable"} <= roles

def output_bit_count(model):
    return sum(1 for term in model.getBitTerms()
               if term.getDirection() != naja.SNLTerm.Direction.Input)

# naja's term roles (SNLDesignModeling::SNLTermRole), as sent in "role".
# Kept in step with termRoleName() in LocalSNLProvider.cpp.
_TERM_ROLE_NAMES = {
    "Clock": "clock", "DataInput": "data_input", "AsyncReset": "async_reset", "AsyncSet": "async_set",
    "SyncReset": "sync_reset", "SyncSet": "sync_set", "Enable": "enable",
    "MemoryReadAddress": "memory_read_address", "MemoryReadData": "memory_read_data",
    "MemoryWriteAddress": "memory_write_address", "MemoryWriteData": "memory_write_data",
    "MemoryWriteEnable": "memory_write_enable", "ScanInput": "scan_input",
    "ScanEnable": "scan_enable", "AsyncLoad": "async_load", "AsyncLoadData": "async_load_data",
    # DataOutput and Other (unset): no "role".
}


@functools.lru_cache(maxsize=None)
def _term_role_names():
    return {int(getattr(naja.SNLTermRole, attr)): name
            for attr, name in _TERM_ROLE_NAMES.items()}


def term_role(term):
    """The pin's naja role (SNLBitTerm/SNLInstTerm.getRole()) as sent in
    "role" ("clock", "data_input", "async_reset", ...), or None for
    DataOutput or no role set. An SNLInstTerm also sees the
    roles a parameterized primitive takes from its instance's parameters."""
    get_role = getattr(term, "getRole", None)
    if get_role is None:
        return None
    return _term_role_names().get(int(get_role()))


def with_clock(entry, term, inst_term=None):
    # Only sent when set: "clock" marks a flip-flop's clock pin (see
    # drawDffInstance), "role" a pin naja gives a role other than
    # DataOutput (fanout summaries grouped by role; a scan flop's mux) or a
    # mux's input (mux_pin_role()), "inverted" a pin drawn with a bubble.
    if term.isClock():
        entry["clock"] = True
    if is_inverted_pin(term):
        entry["inverted"] = True
    role = term_role(inst_term if inst_term is not None else term) or mux_pin_role(term)
    if role is not None:
        entry["role"] = role
    return entry

def is_anonymous_constant_net(net):
    # Anonymous scalar constant nets (1'b0/1'b1 tie-offs, e.g. an unconnected
    # input najaeda ties off implicitly) are structural noise, not
    # user-authored signals -- filtered out of both has_nets and the Nets
    # tree listing, same spirit as has_visible_primitive_instances() filtering
    # isAssign() primitives. Named or bus constants are left alone: a name
    # means someone authored it, and a bus is shown as a whole even if every
    # bit happens to be tied.
    return (not net.getName()
            and not isinstance(net, naja.SNLBusNet)
            and (net.isConstant0() or net.isConstant1()))


# A bit net's structural constant value: what an Assign0/Supply0 ("0"),
# Assign1/Supply1 ("1"), AssignX ("x") or AssignZ ("z") net drives; None
# for an ordinary net. naja's net type, never a name or a sampled value.
# Same as LocalSNLProvider.cpp's netConstant().
_NET_CONSTANTS = (("isConstant0", "0"), ("isConstant1", "1"),
                  ("isConstantX", "x"), ("isConstantZ", "z"))
_EQUIPOTENTIAL_CONSTANTS = (("isConst0", "0"), ("isConst1", "1"),
                            ("isConstX", "x"), ("isConstZ", "z"))


def net_constant(net):
    if net is None:
        return None
    for check, value in _NET_CONSTANTS:
        if getattr(net, check)():
            return value
    return None


def equipotential_constant(equipotential):
    # naja's own summary of the equipotential: the value its constant nets
    # drive, None when it has none or they disagree.
    for check, value in _EQUIPOTENTIAL_CONSTANTS:
        if getattr(equipotential, check)():
            return value
    return None


def constant_source_json(path_levels, net, value):
    # One "constant_sources" entry: a constant net segment driving the
    # equipotential, at `path_levels` ([name, child_id, model] each, [] =
    # the top), named as pins name their nets (net_fields()).
    return {"value": value, "path": path_levels, **net_fields(net)}


def is_port_net(net):
    # Every bit on a term of its design: a port's net, which the selection
    # panel lists as the port rather than again as a net. A bus with only
    # some bits on ports isn't one (its other bits are internal). Mirrors
    # isPortNet() in LocalSNLProvider.cpp.
    bits = net.getBits() if isinstance(net, naja.SNLBusNet) else [net]
    return all(any(True for _ in bit.getBitTerms()) for bit in bits)

def has_nets(design):
    # No hasNets() convenience binding (unlike hasTerms()/hasNonPrimitiveInstances());
    # short-circuit on the first visible net rather than materializing the whole list.
    return any(not is_anonymous_constant_net(net) for net in design.getNets())

# ---------------------------------------------------------------------------
# Source references (see docs/source_information.md)
# ---------------------------------------------------------------------------
# naja keeps, per object, an optional *declaration* (where the object is
# written in the loaded input: a gate's line in the netlist, an instance's
# instantiation, a design's definition) and ordered *origins* (where it came
# from upstream, e.g. Yosys `src` RTL lines), each qualified by provider,
# language and representation ("" = unknown, never guessed). Older frontends
# only fill the unclassified legacy slot (getSourceLoc()), sent as role
# "legacy" when the object has no typed reference. LocalSNLProvider.cpp's
# objectSources() mirrors this.

def _source_range_json(loc):
    file, line, column, end_line, end_column = loc
    return {"file": file, "line": line, "column": column,
            "end_line": end_line, "end_column": end_column}


def _source_reference_json(role, reference, index=None):
    loc, provider, language, representation = reference
    entry = {"role": role, **_source_range_json(loc), "provider": provider,
             "language": language, "representation": representation}
    if index is not None:
        entry["index"] = index
    return entry


def object_sources(obj):
    """The source entries of one design object or design: its declaration,
    its origins in order, or else its legacy location."""
    entries = []
    declaration = obj.getSourceDeclaration()
    if declaration is not None:
        entries.append(_source_reference_json("declaration", declaration))
    for index, origin in enumerate(obj.getSourceOrigins()):
        entries.append(_source_reference_json("origin", origin, index))
    if not entries and obj.hasSourceLoc():
        entries.append({"role": "legacy", **_source_range_json(obj.getSourceLoc()),
                        "provider": "", "language": "", "representation": ""})
    return entries


def has_sources(obj, model=None):
    """Whether object_sources(obj) (plus the model's definition, for an
    instance) would list anything -- the has_sources flag of tree rows and
    schematic boxes."""
    # hasSourceReferences(): declaration or origins, without building them.
    return (obj.hasSourceReferences() or obj.hasSourceLoc()
            or (model is not None and model.getSourceDeclaration() is not None))


def bus_has_sources(bus, bits):
    # A bus row offers its sources if the bus or any of its bits has some
    # (a bit row inherits the flag; a bit with none of its own shows the bus's).
    return has_sources(bus) or any(has_sources(bit) for bit in bits)


def with_sources(entry, flag):
    # Only sent when set, like "clock".
    if flag:
        entry["has_sources"] = True
    return entry


def model_fields(model):
    """The fields of an instance entry that depend on its model only: its
    gate type, design_ref, what it holds and whether its definition has a
    source reference (`declared`, not sent: has_sources is per instance)."""
    fields = {
        "model_name": model.getName(),
        "primitive_type": get_primitive_type(model),
        "design_ref": {
            "db_id": model.getDB().getID(),
            "library_id": model.getLibrary().getID(),
            "design_id": model.getID(),
        },
        "has_terms": model.hasTerms(),
        "has_primitives": has_visible_primitive_instances(model),
        "has_instances": model.hasNonPrimitiveInstances(),
        "has_nets": has_nets(model),
    }
    with_blackbox(fields, model)
    return fields, model.getSourceDeclaration() is not None


def serialize_model(model, child_id, name):
    """The top design's entry (the tree's root): an instance entry with
    the model's fields inline."""
    fields, _ = model_fields(model)
    return with_sources({"name": name, "child_id": child_id, **fields},
                        has_sources(model))


def instance_entries(instances):
    """A tree level's `models` and `children`: each model's
    model_fields() once in `models`, in order of first use, and per
    instance only its own fields, naming its model by index -- a gate-level
    module has a hundred thousand instances of a few dozen cells, so
    repeating the model's fields made most of the reply, and classifying the
    cell (get_primitive_type()) most of the cost of an entry. Assigns are
    left out."""
    models, children, index = [], [], {}
    for instance in instances:
        model = instance.getModel()
        if model.isAssign():
            continue
        key = _design_key(model)
        entry = index.get(key)
        if entry is None:
            fields, declared = model_fields(model)
            entry = index[key] = (len(models), declared)
            models.append(fields)
        position, declared = entry
        # has_sources(instance, model), with the model's part from the table.
        children.append(with_sources(
            {"name": instance.getName(), "child_id": instance.getID(), "model": position},
            declared or instance.hasSourceReferences() or instance.hasSourceLoc()))
    return models, children


def direction_to_int(direction):
    if direction == naja.SNLTerm.Direction.Input:
        return 0
    elif direction == naja.SNLTerm.Direction.Output:
        return 1
    else:
        return 2

def direction_to_string(direction):
    # Matches Types.h's toString(Direction) on the C++ side (LocalSNLProvider
    # uses the same enum ordering via wireDirection()/Direction).
    return ["Input", "Output", "Inout"][direction_to_int(direction)]


def _is_undefined(direction):
    return direction == naja.SNLTerm.Direction.Undefined


def _design_key(design):
    return (design.getDB().getID(), design.getLibrary().getID(), design.getID())


def _bit_term_key(term):
    bit = term.getBit() if isinstance(term, naja.SNLBusTermBit) else None
    return (_design_key(term.getDesign()), term.getID(), bit)


def infer_unknown_directions(top):
    """Directions for the pins naja left Undefined (the cells a Verilog load
    makes up for modules it doesn't know), inferred from how the netlist
    connects them: {bit term key: "input" | "output" | None (conflict)}.
    The same rules as src/DirectionInference.h, which explains them; shared
    cases in tests/data/unknown_cell_protocol_cases.json."""
    decided = {}
    if top is None:
        return decided
    designs, seen, pending = [], set(), [top]
    while pending:
        design = pending.pop()
        key = _design_key(design)
        if key in seen:
            continue
        seen.add(key)
        if design.isPrimitive() or design.isBlackBox():
            continue
        designs.append(design)
        pending.extend(inst.getModel() for inst in design.getInstances())

    nets = [net for design in designs for net in design.getBitNets()
            if any(_is_undefined(it.getBitTerm().getDirection()) for it in net.getInstTerms())]
    if not nets:
        return decided

    def known(term):
        direction = term.getDirection()
        if not _is_undefined(direction):
            return direction
        inferred = decided.get(_bit_term_key(term))
        if inferred == "input":
            return naja.SNLTerm.Direction.Input
        if inferred == "output":
            return naja.SNLTerm.Direction.Output
        return None

    # Every pass reads only what the passes before it decided.
    while True:
        votes = {}  # key -> [input, output]
        for net in nets:
            drivers = 1 if net.isConstant0() or net.isConstant1() else 0
            readers = 0
            inout = False
            unknown = []
            for component in net.getComponents():
                if isinstance(component, naja.SNLInstTerm):
                    term = component.getBitTerm()
                    direction = known(term)
                    if direction == naja.SNLTerm.Direction.Output:
                        drivers += 1
                    elif direction == naja.SNLTerm.Direction.Input:
                        readers += 1
                    elif direction == naja.SNLTerm.Direction.InOut:
                        inout = True
                    else:
                        unknown.append(_bit_term_key(term))
                else:
                    # The net's design's own port, seen from inside.
                    direction = component.getDirection()
                    if direction == naja.SNLTerm.Direction.Input:
                        drivers += 1
                    elif direction == naja.SNLTerm.Direction.Output:
                        readers += 1
                    else:
                        inout = True
            if not unknown:
                continue
            if drivers:
                for key in unknown:
                    votes.setdefault(key, [False, False])[0] = True
            elif not inout and readers and len(unknown) == 1:
                votes.setdefault(unknown[0], [False, False])[1] = True
        learned = False
        for key, (is_input, is_output) in votes.items():
            if key in decided:
                continue  # a conflict, for good
            decided[key] = None if is_input and is_output else "input" if is_input else "output"
            learned = learned or not (is_input and is_output)
        if not learned:
            return decided


# The inference for the current top, computed the first time an Undefined
# pin is sent; dropped on every load_root (a viewer starting over, maybe on
# an edited design).
_inference = {"top": None, "decided": None}


def reset_direction_inference():
    _inference["top"] = None
    _inference["decided"] = None


def _inferred(term):
    top = naja.NLUniverse.get().getTopDesign()
    key = _design_key(top) if top is not None else None
    if _inference["decided"] is None or _inference["top"] != key:
        _inference["decided"] = infer_unknown_directions(top)
        _inference["top"] = key
    return _inference["decided"].get(_bit_term_key(term))


def wire_direction(term):
    """A term's direction on the wire, as (direction int, status): naja's
    own with status None; for a pin naja left Undefined, the inferred one
    with "inferred", else Inout with "unknown". A bus: its bits' when they
    all agree. Mirrors wireDirection() in LocalSNLProvider.cpp."""
    if isinstance(term, naja.SNLBusTerm):
        common = None
        for bit in term.getBits():
            w = wire_direction(bit)
            if common is None:
                common = w
            elif common[0] != w[0] or (common[1] is None) != (w[1] is None):
                return (2, "unknown")
        return common or (2, "unknown")
    direction = term.getDirection()
    if not _is_undefined(direction):
        return (direction_to_int(direction), None)
    inferred = _inferred(term)
    if inferred == "input":
        return (0, "inferred")
    if inferred == "output":
        return (1, "inferred")
    return (2, "unknown")


def with_direction(entry, term):
    # "direction", plus "direction_status" only for a pin naja left Undefined.
    direction, status = wire_direction(term)
    entry["direction"] = direction
    if status:
        entry["direction_status"] = status
    return entry


def direction_label(term):
    # The Properties tab's "Direction" (directionLabel() in LocalSNLProvider.cpp).
    direction, status = wire_direction(term)
    if status == "unknown":
        return "Unknown"
    name = ["Input", "Output", "Inout"][direction]
    return f"{name} (inferred)" if status else name


def blackbox_kind(model):
    """"user" for a module the design declares with no contents, "unknown"
    for a cell no loaded library or source defines, None otherwise."""
    if model is None:
        return None
    if model.isAutoBlackBox():
        return "unknown"
    if model.isUserBlackBox():
        return "user"
    return None


def with_blackbox(entry, model):
    # Sparse "blackbox" on an instance entry (withBlackbox() in LocalSNLProvider.cpp).
    kind = blackbox_kind(model)
    if kind:
        entry["blackbox"] = kind
    return entry


def instance_type_label(model):
    # The Properties tab's "Type" (instanceTypeLabel() in LocalSNLProvider.cpp).
    if model is not None and model.isPrimitive():
        return "Primitive"
    kind = blackbox_kind(model)
    if kind == "unknown":
        return "Unknown cell"
    if kind == "user":
        return "Black box"
    return "Hierarchical"


def _is_instance_id(value):
    # bool is an int subclass: True must not pass for instance 1.
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def resolve_request_path(top, request):
    """The instance a request names, root excluded: by "id_path" (instance
    ids, preferred: the only way to name an anonymous instance) or else by
    "path" (instance names) -- see CLAUDE.md's "Path matching convention".

    Returns (design, chain): `chain` lists the instances from the top down,
    `design` owns any terminal/net lookup there (top for an empty path, else
    the last instance's model). (None, None) if the path doesn't resolve.
    Mirrors LocalSNLProvider.cpp's resolveRequestPath().
    """
    design = top
    chain = []
    id_path = request.get("id_path")
    if isinstance(id_path, list):
        for inst_id in id_path:
            if not _is_instance_id(inst_id):
                return None, None
            instance = design.getInstanceByID(inst_id) if design else None
            if instance is None:
                return None, None
            chain.append(instance)
            design = instance.getModel()
        return design, chain
    for name in request.get("path") or []:
        # "" never names an instance: anonymous ones need id_path.
        if not isinstance(name, str) or not name:
            return None, None
        instance = design.getInstance(name) if design else None
        if instance is None:
            return None, None
        chain.append(instance)
        design = instance.getModel()
    return design, chain


def display_name(instance):
    # An instance's name for a human to read, "<#id>" when it's anonymous;
    # same as displayName() in Types.h. Display only, never parsed back.
    return instance.getName() or f"<#{instance.getID()}>"


def display_path(chain):
    return "/".join(display_name(inst) for inst in chain)


# Upper bound on nets returned by one trace_driver request (mirrors
# LocalSNLProvider's kMaxTraceNets): every net is a schematic wire plus its
# instance boxes, so an unbounded cone through a big design would bury the view.
MAX_TRACE_NETS = 500


def resolve_start_point(top, path_ids, term_id, bit):
    # The net-component a load_equipotential/trace_driver request starts from:
    # a top-level bit term (empty path), or the SNLOccurrence of the tail
    # instance's inst term. Returns None if it can't be resolved.
    path = get_path(top, path_ids)
    if path is None:
        return None
    if path.empty():
        term = top.getTermByID(term_id)
        if term is None:
            return None
        if bit is not None:
            if not isinstance(term, naja.SNLBusTerm):
                return None
            return term.getBusTermBit(bit)
        return term
    design = path.getModel()
    term = design.getTermByID(term_id)
    if term is None:
        return None
    if bit is not None:
        if not isinstance(term, naja.SNLBusTerm):
            return None
        term = term.getBusTermBit(bit)
    inst_term = path.getTailInstance().getInstTerm(term)
    if inst_term is None:
        return None
    return naja.SNLOccurrence(path.getHeadPath(), inst_term)


def term_key(term):
    return ("T", term.getID(),
            term.getBit() if isinstance(term, naja.SNLBusTermBit) else None)


def occurrence_key(occ):
    inst_term = occ.getInstTerm()
    return (tuple(inst.getID() for inst in occ.getPath().getInstances()),
            inst_term.getInstance().getID(),
            term_key(inst_term.getBitTerm()))


def net_display_name(net):
    # "name" for a scalar net, "name[bit]" for a bus-net bit; None when the
    # pin is unconnected.
    if net is None:
        return None
    if isinstance(net, naja.SNLBusNetBit):
        return f"{net.getName()}[{net.getBit()}]"
    return net.getName()


def net_fields(net):
    # The net a pin is on, at the pin's own level: "net" (net_display_name)
    # and "net_id" (a bus bit's: its bus's id); nothing for an unconnected
    # pin; and "net_bit" on a bus-net bit. Same as LocalSNLProvider.cpp's
    # setNet().
    if net is None:
        return {}
    if isinstance(net, naja.SNLBusNetBit):
        return {"net": net_display_name(net), "net_id": net.getBus().getID(), "net_bit": net.getBit()}
    return {"net": net_display_name(net), "net_id": net.getID()}


def inline_constant_fields(inst_term, direction):
    # Look at the pin's immediate net, before following assigns or ports.
    if inst_term is None or direction != 0:
        return {}
    net = inst_term.getNet()
    if isinstance(net, naja.SNLScalarNet) and not net.getName():
        net_type = net.getTypeAsString()
        if net_type in ("Assign0", "Assign1", "AssignX", "AssignZ"):
            return {"inline_constant": net_type[-1].lower()}
    return {}


def inst_term_json(parent_path, inst_term):
    # One instance pin of a net, as an equipotential "occurrences" entry:
    # `parent_path` holds the levels above the pin's instance ([name,
    # child_id, model_name] each), the instance itself is appended. Same as
    # LocalSNLProvider.cpp's instTermOccurrenceJson().
    instance = inst_term.getInstance()
    # Each path entry is [name, child_id, model_name]: the model name lets
    # the schematic label the hierarchical module boxes it draws around a
    # driver trace (see EquipotentialView's hierarchy grouping).
    path = list(parent_path)
    path.append([instance.getName(), instance.getID(), instance.getModel().getName()])
    term = inst_term.getBitTerm()
    inst_model = instance.getModel()
    facts = model_facts(inst_model)
    entry = with_blackbox(with_sources(with_clock(with_direction({
        "path": path,
        # "child_id", like every other term entry and LocalSNLProvider:
        # the viewer sends it back to name this pin (pin clicks, traces,
        # review anchors).
        "child_id": term.getID(),
        "name": term.getName(),
        "bit": term.getBit() if isinstance(term, naja.SNLBusTermBit) else None,
        "design_ref": {
            "db_id": inst_model.getDB().getID(),
            "library_id": inst_model.getLibrary().getID(),
            "design_id": inst_model.getID(),
        },
        "primitive_type": facts.primitive_type,
        "has_instances": facts.has_instances,
        # Lets the view tell whether every pin of this instance is already
        # on screen (solid box) or only a subset (dashed, expandable).
        "bit_term_count": facts.bit_term_count,
        # Net on this inst term inside the instance's parent design: the
        # schematic names a wire tree by its driver's net.
        **net_fields(inst_term.getNet()),
    }, term), term, inst_term), has_sources(instance, inst_model)), inst_model)
    entry.update(inline_constant_fields(inst_term, entry["direction"]))
    return entry


def bit_term_json(term):
    # A top-level port as an equipotential "terms" entry.
    return with_direction({
        "name": term.getName(),
        "child_id": term.getID(),
        "bit": term.getBit() if isinstance(term, naja.SNLBusTermBit) else None,
        **net_fields(term.getNet()),
    }, term)


def equipotential_to_json(equipotential, sinks=None):
    # Wire-format body of an equipotential (no "response" key): its top-level
    # terms plus every leaf inst-term occurrence on the net.
    # With `sinks` (a set of term_key/occurrence_key values) only the net's
    # drivers and those listed receivers are emitted -- a driver trace shows
    # the path it followed, not every reader on the net.
    occurrences = []
    terms = []
    occurrence_index = {}
    term_index = {}
    for occ in equipotential.getInstTermOccurrences():
        instTerm = occ.getInstTerm()
        if (sinks is not None
                and wire_direction(instTerm.getBitTerm())[0] == 0
                and occurrence_key(occ) not in sinks):
            continue
        occurrence_index[occurrence_key(occ)] = len(occurrences)
        # The occurrence path is to the parent design.
        parent_path = [[inst.getName(), inst.getID(), inst.getModel().getName()]
                       for inst in occ.getPath().getInstances()]
        occurrences.append(inst_term_json(parent_path, instTerm))
    for term in equipotential.getTerms():
        # A top-level output is a receiver of the net; an input/inout drives it.
        if (sinks is not None
                and term.getDirection() == naja.SNLTerm.Direction.Output
                and term_key(term) not in sinks):
            continue
        term_index[term_key(term)] = len(terms)
        terms.append(bit_term_json(term))
    sources = []
    body = {"occurrences": occurrences, "terms": terms,
            "graph": graph_json(equipotential, occurrence_index, term_index, sources)}
    # Constant drivers: naja's summary ("constant"), and each constant net
    # segment the graph kept ("constant_sources"), so the viewer can draw a
    # source where the constant is. Sparse: absent on an ordinary net.
    constant = equipotential_constant(equipotential)
    if constant is not None:
        body["constant"] = constant
    if sources:
        body["constant_sources"] = sources
    return body


def equipotential_with_graph(start):
    # An equipotential computed with the graph the "graph" field needs.
    return naja.SNLEquipotential(start, mode=naja.SNLEquipotential.Mode.TraverseAssigns,
                                 keep_graph=True)


def _path_entry(instance):
    return [instance.getName(), instance.getID(), instance.getModel().getName()]


def graph_json(equipotential, occurrence_index, term_index, constant_sources=None):
    # The net's structure across the hierarchy, from naja's equipotential
    # graph: one node per net segment (a net occurrence: the net in one
    # design, at one path), the leaves and top terms on it as indices into
    # the body's "occurrences"/"terms" (`occurrence_index`/`term_index`, by
    # occurrence_key/term_key), and the edges joining segments -- "port"
    # through the pin of a non-leaf instance (outer -> inner, the pin as an
    # occurrence entry whose path ends with that instance), "assign" through
    # an assign (input -> output). Every branch holding none of the listed
    # pins is pruned: a module the net enters but reaches nothing in, or, in
    # a trace's partial net, the way to a reader it doesn't list. Nodes keep
    # naja's discovery order. A segment whose net is a constant (its
    # "constant" value, net_constant()) drives the net, so it's kept like a
    # listed one, and added to `constant_sources` (constant_source_json()).
    # Same as LocalSNLProvider.cpp's graphJson().
    out = {"nodes": [], "edges": []}
    graph = equipotential.getGraph()
    if graph is None:
        return out
    nodes, edges = graph
    constants = [net_constant(net_occurrence.getObject()) for net_occurrence, _, _ in nodes]
    is_listed = [constants[i] is not None or
                 any(occurrence_key(leaf) in occurrence_index for leaf in leaves) or
                 any(term_key(term) in term_index for term in node_terms)
                 for i, (_, leaves, node_terms) in enumerate(nodes)]
    alive = [True] * len(nodes)
    degree = [0] * len(nodes)
    incident = [[] for _ in nodes]
    for e, (_, _, a, b) in enumerate(edges):
        if a == b:
            continue
        for end in (a, b):
            degree[end] += 1
            incident[end].append(e)
    dangling = [i for i in range(len(nodes)) if not is_listed[i] and degree[i] <= 1]
    while dangling:
        i = dangling.pop()
        if not alive[i]:
            continue
        alive[i] = False
        for e in incident[i]:
            _, _, a, b = edges[e]
            other = b if a == i else a
            if alive[other]:
                degree[other] -= 1
                if degree[other] <= 1 and not is_listed[other]:
                    dangling.append(other)

    new_index = {}
    for i, (net_occurrence, leaves, node_terms) in enumerate(nodes):
        if not alive[i]:
            continue
        new_index[i] = len(out["nodes"])
        net = net_occurrence.getObject()
        entry = {"path": [_path_entry(inst) for inst in net_occurrence.getPath().getInstances()],
                 **net_fields(net)}
        if isinstance(net, naja.SNLBusNetBit):
            entry["bit"] = net.getBit()
        entry["occurrences"] = [occurrence_index[k] for k in map(occurrence_key, leaves)
                                if k in occurrence_index]
        entry["terms"] = [term_index[k] for k in map(term_key, node_terms) if k in term_index]
        if constants[i] is not None:
            entry["constant"] = constants[i]
            if constant_sources is not None:
                constant_sources.append(constant_source_json(entry["path"], net, constants[i]))
        out["nodes"].append(entry)
    for kind, crossing, a, b in edges:
        if a == b or not alive[a] or not alive[b]:
            continue
        port = kind == naja.SNLEquipotential.EdgeKind.Port
        entry = {"kind": "port" if port else "assign", "from": new_index[a], "to": new_index[b]}
        if port:
            inst_term = crossing.getInstTerm()
            term = inst_term.getBitTerm()
            pin = with_direction({
                "name": term.getName(),
                "child_id": term.getID(),
                "path": [_path_entry(inst) for inst in crossing.getPath().getInstances()]
                        + [_path_entry(inst_term.getInstance())],
            }, term)
            if isinstance(term, naja.SNLBusTermBit):
                pin["bit"] = term.getBit()
            pin.update(inline_constant_fields(inst_term, pin["direction"]))
            entry["pin"] = pin
        out["edges"].append(entry)
    return out
def equipotential_key(equipotential):
    # Identity of a net for de-duplicating the cone: the set of things on it.
    return (frozenset(occurrence_key(occ) for occ in equipotential.getInstTermOccurrences()),
            frozenset(term_key(term) for term in equipotential.getTerms()))


def sink_key(sink):
    # `sink` is an SNLOccurrence of an inst term, or a top-level bit term.
    if isinstance(sink, naja.SNLOccurrence):
        return occurrence_key(sink)
    return term_key(sink)


def trace_driver_cone(starts, *, fan_in=True):
    # Breadth-first from the start nets toward the drivers, so each net in the
    # result shares an instance with an earlier one (the layout relies on that
    # to chain nets left-to-right). The cone ends at sequential cells and at
    # cells with no timing model (blackboxes): no combinational arc to cross.
    # Each net carries the receiver pins the trace entered it through (the
    # start pin, or the input pin of the cell being crossed); a net reached
    # through several of them accumulates all of them.
    # Returns ([(SNLEquipotential, sinks)], truncated).
    mode = naja.SNLEquipotential.Mode.TraverseAssigns
    cone = []
    index_of = {}

    def enqueue(sink):
        equipotential = equipotential_with_graph(sink)
        key = equipotential_key(equipotential)
        if key not in index_of:
            index_of[key] = len(cone)
            cone.append((equipotential, set()))
        cone[index_of[key]][1].add(sink_key(sink))
        return key

    for start in starts:
        if start is not None:
            enqueue(start)

    i = 0
    while fan_in and i < len(cone):
        for occ in list(cone[i][0].getInstTermOccurrences()):
            driver = occ.getInstTerm()
            if driver.getDirection() != naja.SNLTerm.Direction.Output:
                continue
            model = driver.getInstance().getModel()
            if model.isSequential() or not model.hasModeling():
                continue
            for inp in naja.SNLInstance.getCombinatorialInputs(driver):
                sink = naja.SNLOccurrence(occ.getPath(), inp)
                # Already-known nets don't grow the cone, so only cap new ones.
                if (len(cone) >= MAX_TRACE_NETS and
                        equipotential_key(naja.SNLEquipotential(sink, mode=mode)) not in index_of):
                    return cone, True
                enqueue(sink)
        i += 1
    return cone, False


# ---------------------------------------------------------------------------
# Timing paths
# ---------------------------------------------------------------------------

def _unescaped(text):
    # A flat name as tools write it, its escaping backslashes removed
    # ("a\/b" -> "a/b").
    return re.sub(r"\\(.)", r"\1", text)


def _spellings(text):
    plain = _unescaped(text)
    return (text,) if plain == text else (plain, text)


def resolve_flat_pin(top, text, separator="/"):
    """The pin a timing engine's flat name spells: instance names and the
    terminal joined with `separator` ("u1/u2/A[3]"; ":" before the terminal
    is read too), separators in a name possibly escaped with a backslash.
    Matched against the design, never split blindly: a separator ends a name
    only where such an instance exists. Returns (chain, term, bit), raises
    ValueError when nothing, or more than one pin, matches. Mirrors
    LocalSNLProvider.cpp's resolveFlatPin()."""
    found = {}

    def terminal(design, chain, rest):
        for name in _spellings(rest):
            term = design.getTerm(name)
            if term is not None:
                bit = term.getBit() if isinstance(term, naja.SNLBusTermBit) else None
                found.setdefault((tuple(i.getID() for i in chain), term.getID(), bit),
                                 (chain, term, bit))
            match = re.fullmatch(r"(.+)\[(-?[0-9]+)\]", name)
            bus = design.getTerm(match[1]) if match else None
            if isinstance(bus, naja.SNLBusTerm) and bus.getBusTermBit(int(match[2])) is not None:
                bit = int(match[2])
                found.setdefault((tuple(i.getID() for i in chain), bus.getID(), bit),
                                 (chain, bus, bit))

    def walk(design, chain, rest):
        terminal(design, chain, rest)
        for at in range(1, len(rest)):
            last = rest[at] == ":"
            step = 1 if last else len(separator)
            if not last and not rest.startswith(separator, at):
                continue
            for name in _spellings(rest[:at]):
                instance = design.getInstance(name)
                if instance is None:
                    continue
                below = chain + [instance]
                if last:
                    terminal(instance.getModel(), below, rest[at + step:])
                else:
                    walk(instance.getModel(), below, rest[at + step:])
                break

    if not isinstance(text, str) or not text:
        raise ValueError("a pin's name is a non-empty string")
    if not isinstance(separator, str) or not separator:
        raise ValueError("the separator is a non-empty string")
    walk(top, [], text)
    if not found:
        raise ValueError(f"no pin {text} in the design")
    if len(found) > 1:
        raise ValueError(f"{text} names several pins: give its id_path and term_id")
    return next(iter(found.values()))


def resolve_path_pin(top, address, separator="/"):
    """One point of a timing path -> (chain, term, bit): by "pin", a flat
    name (resolve_flat_pin()), or as get_properties names a pin: "id_path"
    or "path", "term_id" or "terminal", and "bit" on a bus. Raises
    ValueError."""
    if address.get("pin") is not None:
        chain, term, bit = resolve_flat_pin(top, address["pin"], separator)
    else:
        design, chain = resolve_request_path(top, address)
        if design is None:
            raise ValueError("no such instance")
        term, label = request_term_or_net(design, address, "term")
        if term is None:
            raise ValueError(f"no terminal {label}" if label else "no pin named")
        bit = address.get("bit")
        if bit is not None and (not isinstance(term, naja.SNLBusTerm)
                                or not isinstance(bit, int) or isinstance(bit, bool)
                                or term.getBusTermBit(bit) is None):
            raise ValueError(f"{label} has no bit {bit}")
    if isinstance(term, naja.SNLBusTerm) and bit is None:
        raise ValueError(f"{term.getName() or 'the terminal'} is a bus: name one bit")
    return chain, term, bit


def path_pin_json(chain, term, bit):
    # A resolved point, by ids and names.
    entry = {"id_path": [i.getID() for i in chain], "path": [i.getName() for i in chain],
             "term_id": term.getID(), "terminal": term.getName()}
    if bit is not None:
        entry["bit"] = bit
    return entry


def _leaf_pins(equipotential):
    # (instance ids, occurrence, receives) of each leaf pin of a net.
    for occ in equipotential.getInstTermOccurrences():
        inst_term = occ.getInstTerm()
        ids = tuple(i.getID() for i in occ.getPath().getInstances()) \
            + (inst_term.getInstance().getID(),)
        yield ids, occ, wire_direction(inst_term.getBitTerm())[0] == 0


def path_nets(points):
    """The nets a timing path runs through, from its pins in signal order
    (start points as resolve_start_point() gives them). Each net is listed
    once, with the receivers the path enters cells by. An engine may leave
    pins out (a cell's input, or its output) or list a module's own pins:
    what links one net to the next is a cell with a receiver on the first
    and a driver on the second. Returns ([(SNLEquipotential, sinks)] in
    signal order, [drives] per point, gaps): `gaps` holds the index of each
    point the design has no such link after. Same as
    LocalSNLProvider.cpp's pathNets()."""
    runs, drives = [], []
    for index, point in enumerate(points):
        equipotential = equipotential_with_graph(point)
        key = equipotential_key(equipotential)
        if not runs or runs[-1]["key"] != key:
            runs.append({"key": key, "net": equipotential, "pins": list(_leaf_pins(equipotential)),
                         "sinks": set(), "into": set(), "from": set(), "driven": False})
        run = runs[-1]
        run["last"] = index
        mine = sink_key(point)
        if isinstance(point, naja.SNLOccurrence):
            pin = next(((ids, receives) for ids, occ, receives in run["pins"]
                        if occurrence_key(occ) == mine), None)
            drive = pin is not None and not pin[1]
            if pin is not None:
                run["from" if drive else "into"].add(pin[0])
                if not drive:
                    run["sinks"].add(mine)
        else:
            drive = point.getDirection() != naja.SNLTerm.Direction.Output
            if not drive:
                run["sinks"].add(mine)
        run["driven"] |= drive
        drives.append(drive)

    gaps = []
    for run, after in zip(runs, runs[1:]):
        drivers = after["from"] or {ids for ids, _, receives in after["pins"] if not receives}
        if run["into"] & drivers:
            continue
        linking = {occurrence_key(occ) for ids, occ, receives in run["pins"]
                   if receives and ids in drivers}
        if linking:
            run["sinks"] |= linking
        else:
            gaps.append(run["last"])

    nets, index_of = [], {}
    for i, run in enumerate(runs):
        # The net the first pin is on, when it's a cell's input (a
        # register's clock), only leads to the path.
        if not run["sinks"] or (i == 0 and len(runs) > 1 and not run["driven"]):
            continue
        if run["key"] in index_of:
            nets[index_of[run["key"]]][1].update(run["sinks"])
        else:
            index_of[run["key"]] = len(nets)
            nets.append((run["net"], run["sinks"]))
    return nets, drives, gaps


def _handle_trace_path(u, request):
    # The nets of one timing path, from its pins: see docs/timing_paths.md.
    top = u.getTopDesign()
    separator = request.get("separator") or "/"
    answers, resolved = [], []  # resolved: (index in answers, start point)
    for address in request.get("points") or []:
        try:
            if top is None or not isinstance(address, dict):
                raise ValueError("no design is loaded" if top is None else "not a pin address")
            chain, term, bit = resolve_path_pin(top, address, separator)
            pin = path_pin_json(chain, term, bit)
            start = resolve_start_point(top, pin["id_path"], pin["term_id"], bit)
            if start is None:
                raise ValueError("no such pin")
        except ValueError as e:
            answers.append({"found": False, "message": str(e)})
            continue
        pin["found"] = True
        if chain:
            pin["model"] = chain[-1].getModel().getName()
        resolved.append((len(answers), start))
        answers.append(pin)
    nets, drives, gaps = path_nets([start for _, start in resolved])
    for (index, _), drive in zip(resolved, drives):
        if drive:
            answers[index]["driver"] = True
    reply = {"response": "trace_path_response",
             # Endpoint first, as a driver trace: the layout's order.
             "equipotentials": [equipotential_to_json(net, sinks) for net, sinks in reversed(nets)],
             "points": answers,
             "gaps": [resolved[i][0] for i in gaps]}
    if "trace_id" in request:
        reply["trace_id"] = request["trace_id"]
    return [reply]


# ---------------------------------------------------------------------------
# Request dispatch
# ---------------------------------------------------------------------------
# Every handler takes the decoded request and returns the list of response
# messages to send back (usually one; [] when the request is ignored). They
# all read the live NLUniverse, so a design edited in the same process (e.g.
# a notebook cell) is what the next request sees.

def _error(response_type, gui_id=0):
    return [{"response": response_type, "gui_id": gui_id}]


def server_info():
    """What answers the viewer, for its About dialog: this package and the
    naja it runs on (LocalSNLProvider sends the same keys)."""
    import najaeda
    from . import __version__
    return {
        "name": "naja-schematic (Python)",
        "version": __version__,
        "naja": naja.getVersion(),
        "naja_git": najaeda.git_hash(),
    }


def _handle_load_root(u, request):
    log.debug("load_root request")
    # A viewer starting over: infer again, in case the design was edited.
    reset_direction_inference()
    top = u.getTopDesign()
    if not top:
        return _error("root_response")
    return [{
        "response": "root_response",
        "root": serialize_model(top, 0, top.getName()),
        "server": server_info(),
    }]


def _handle_design_request(u, request):
    # load_instance / load_primitives / load_instances / load_terms / load_nets:
    # all address a design by its design_ref.
    req_type = request.get("request")
    gui_id = request.get("gui_id", 0)
    design_ref_message = request.get("design_ref")
    if not design_ref_message:
        log.warning("Missing design_ref in %s request", req_type)
        return []

    design_ref = get_design_ref(design_ref_message)
    log.debug("%s for: %s", req_type, design_ref)
    design = u.getSNLDesign(design_ref)
    if not design:
        return _error(f"{req_type}_response", gui_id)

    if req_type == "load_instance":
        return [{
            "response": "instance_response",
            "gui_id": gui_id,
            "instance": {
                "design_ref": {
                    "db_id": design.getDB().getID(),
                    "library_id": design.getLibrary().getID(),
                    "design_id": design.getID(),
                },
                "has_terms": design.hasTerms(),
                "has_primitives": has_visible_primitive_instances(design),
                "has_instances": design.hasNonPrimitiveInstances()
            }
        }]

    if req_type in {"load_primitives", "load_instances"}:
        models, children = instance_entries(
            design.getPrimitiveInstances() if req_type == "load_primitives"
            else design.getNonPrimitiveInstances())
        return [{
            "response": req_type.replace("load_", "") + "_response",
            "gui_id": gui_id,
            "models": models,
            "children": children
        }]

    if req_type == "load_terms":
        terms = []
        for term in design.getTerms():
            is_bus = isinstance(term, naja.SNLBusTerm)
            terms.append(with_sources(with_direction({
                "name": term.getName(),
                "child_id": term.getID(),
                "msb": term.getMSB() if is_bus else None,
                "lsb": term.getLSB() if is_bus else None,
            }, term), bus_has_sources(term, term.getBits()) if is_bus else has_sources(term)))
        return [{"response": "terms_response", "gui_id": gui_id, "children": terms}]

    # load_nets
    nets = []
    for net in design.getNets():
        if is_anonymous_constant_net(net):
            continue
        entry = {"name": net.getName(), "net_id": net.getID()}
        if is_port_net(net):
            entry["port"] = True
        if isinstance(net, naja.SNLBusNet):
            entry["msb"] = net.getMSB()
            entry["lsb"] = net.getLSB()
            with_sources(entry, bus_has_sources(net, net.getBits()))
        else:
            with_sources(entry, has_sources(net))
        nets.append(entry)
    return [{"response": "nets_response", "gui_id": gui_id, "children": nets}]


def _handle_load_equipotential(u, request):
    path_ids = request.get("path", [])
    term_id = request.get("term_id", {})
    bit = request.get("bit", None)
    log.debug("load_equipotential for path: %s term_id: %s bit: %s", path_ids, term_id, bit)
    start_point = resolve_start_point(u.getTopDesign(), path_ids, term_id, bit)
    if start_point is None:
        response = _error("equipotential_response")[0]
    else:
        response = equipotential_to_json(equipotential_with_graph(start_point))
        response["response"] = "equipotential_response"
    # Echoed so the viewer knows which of its traces the net is for (a tree
    # "Show Equipotential"); a schematic pin click sends none.
    if "trace_id" in request:
        response["trace_id"] = request["trace_id"]
    # Also echoed: the pin asked about, and whether it exists. An empty net
    # for a found pin means it's not connected (the viewer marks it), unlike
    # one that didn't resolve.
    response["start"] = {"path": path_ids, "term_id": term_id, "bit": bit}
    response["found"] = start_point is not None
    return [response]


def _handle_trace_driver(u, request):
    # Full combinational fan-in cone of a term's net, back to the drivers:
    # one message holding every net in the cone. "bits" (a list) traces
    # several bits of one bus term at once.
    path_ids = request.get("path", [])
    term_id = request.get("term_id", {})
    bits = request.get("bits", None)
    log.debug("trace_driver for path: %s term_id: %s bit: %s bits: %s",
              path_ids, term_id, request.get("bit"), bits)
    top = u.getTopDesign()
    indices = bits if bits is not None else [request.get("bit")]
    starts = [resolve_start_point(top, path_ids, term_id, bit) for bit in indices]
    fan_in = request.get("fan_in", True)
    cone, truncated = trace_driver_cone(starts, fan_in=fan_in)
    seed_bits = {sink_key(start): bit for bit, start in zip(indices, starts)
                 if bits is not None and start is not None}
    equipotentials = []
    for equi, sinks in cone:
        net = equipotential_to_json(equi, sinks if fan_in else None)
        if bits is not None:
            net["start_bits"] = [seed_bits[key] for key in sorted(sinks & seed_bits.keys())]
        equipotentials.append(net)
    if truncated:
        log.warning("trace_driver: cone truncated at %d nets", MAX_TRACE_NETS)
    reply = {
        "response": "trace_driver_response",
        "equipotentials": equipotentials,
        "truncated": truncated
    }
    # Echoed so the viewer knows which of its traces the nets are for.
    if "trace_id" in request:
        reply["trace_id"] = request["trace_id"]
    if not fan_in:
        reply["fan_in"] = False
    # So is the pin traced from, as for load_equipotential: a box's pin
    # isn't a leaf, so its net lists it nowhere, and the viewer adds it to
    # the first net. Same as LocalSNLProvider.cpp.
    reply["start"] = {"path": path_ids, "term_id": term_id, "bit": request.get("bit", None)}
    return [reply]


def _alone_on_net(component):
    # Whether a pin is the only thing on its net (no net counts too). A
    # constant net drives it: it's not alone.
    net = component.getNet() if component is not None else None
    if net is None:
        return True
    if net_constant(net) is not None:
        return False
    count = 0
    for _ in net.getComponents():
        count += 1
        if count > 1:
            return False
    return True


def is_unconnected_pin(instance, bit_term):
    # A pin whose equipotential would hold only itself: alone on its net
    # outside the instance (none for a top-level port) and inside it (a
    # primitive has no net inside). Conservative: a pin whose net goes up
    # through a port counts as connected, even if nothing is there either,
    # so a pin is never marked unconnected wrongly. Same as
    # LocalSNLProvider.cpp's isUnconnectedPin().
    if instance is not None and not _alone_on_net(instance.getInstTerm(bit_term)):
        return False
    return _alone_on_net(bit_term)


def bit_terms_json(design, connectivity=False, instance=None):
    # Every pin of a design, bus terms expanded bit by bit ("data[3]", with
    # "bit" set) so each gets its own schematic pin. With `connectivity`,
    # the pins of `instance` (or, for None, the design's own ports) nothing
    # else is connected to carry "unconnected": True, so the viewer draws
    # their no-connect cross at once.
    def mark(entry, bit_term):
        if connectivity and is_unconnected_pin(instance, bit_term):
            entry["unconnected"] = True
        if connectivity and instance is not None:
            entry.update(inline_constant_fields(instance.getInstTerm(bit_term), entry["direction"]))
        return entry

    terms = []
    for term in design.getTerms():
        if isinstance(term, naja.SNLBusTerm):
            lo, hi = sorted((term.getLSB(), term.getMSB()))
            for b in range(lo, hi + 1):
                bit_term = term.getBusTermBit(b)
                if bit_term:
                    terms.append(mark(with_clock(with_direction({
                        "name": f"{term.getName()}[{b}]",
                        "child_id": bit_term.getID(),
                        "bit": b,
                    }, bit_term), bit_term), bit_term))
        else:
            terms.append(mark(with_clock(with_direction({
                "name": term.getName(),
                "child_id": term.getID(),
            }, term), term), term))
    return terms


def _handle_expand_instance_terms(u, request):
    # The requesting box's instance path (names and ids), echoed back as is.
    instance_path = request.get("instance_path", [])
    instance_id_path = request.get("instance_id_path", [])
    design_ref = get_design_ref(request.get("design_ref"))
    log.debug("expand_instance_terms for instance_path=%r design_ref=%s", instance_path, design_ref)
    design = u.getSNLDesign(design_ref) if design_ref else None
    if not design:
        log.warning("expand_instance_terms: design not found for %s", design_ref)
    # The instance itself, for its pins' connectivity (when it resolves to
    # one of this model).
    instance = None
    top = u.getTopDesign()
    if design and top is not None:
        resolved, chain = resolve_request_path(top, {"id_path": instance_id_path})
        def ref(d):
            return (d.getDB().getID(), d.getLibrary().getID(), d.getID())
        if chain and ref(resolved) == ref(design):
            instance = chain[-1]
    return [{
        "response": "expanded_instance_terms",
        "instance_path": instance_path,
        "instance_id_path": instance_id_path,
        "terms": bit_terms_json(design, instance is not None, instance) if design else []
    }]


def instance_box_json(chain):
    """An instance (the last of `chain`, the instances down to it) as the
    viewer draws it alone: its path, its model's fields and every pin."""
    design = chain[-1].getModel()
    box = {
        "path": [_path_entry(inst) for inst in chain],
        "primitive_type": get_primitive_type(design),
        "design_ref": {
            "db_id": design.getDB().getID(),
            "library_id": design.getLibrary().getID(),
            "design_id": design.getID(),
        },
        "has_instances": (design.hasNonPrimitiveInstances() or
                          has_visible_primitive_instances(design)),
        "terms": bit_terms_json(design, True, chain[-1]),
    }
    with_sources(box, has_sources(chain[-1], design))
    return with_blackbox(box, design)


def _handle_resolve_instance(u, request):
    # Everything the viewer needs to show one instance, given only its path
    # -- "id_path" (preferred) or "path" (names), as get_properties and
    # diagnosis items: the child_id/model of each path level, to reveal it
    # in the tree and address its pins, plus its full pin list, to draw it
    # alone in the schematic as a starting point. The reply's path/id_path
    # are the resolved instance's when found, the request's otherwise.
    top = u.getTopDesign()
    reply = {"response": "instance_resolved",
             "path": list(request.get("path") or []), "found": False}
    if isinstance(request.get("id_path"), list):
        reply["id_path"] = list(request["id_path"])
    if top is None:
        return [reply]
    design, chain = resolve_request_path(top, request)
    if design is None:
        log.warning("resolve_instance: could not resolve instance path %s",
                    request.get("id_path", request.get("path")))
        return [reply]
    reply["path"] = [inst.getName() for inst in chain]
    reply["id_path"] = [inst.getID() for inst in chain]
    reply["found"] = True
    if not chain:
        return [reply]  # the top design itself
    reply["instance"] = instance_box_json(chain)
    return [reply]


# Mirrors LocalSNLProvider.cpp's kMaxSearchResults.
MAX_SEARCH_RESULTS = 1000


def name_pattern(pattern, case_sensitive=False):
    """(matches, is_exactly): predicates on a name for a search pattern, by
    the rules of the viewer's filters (src/NamePattern.h): text matches the
    names containing it; with "*" or "?", it's a glob over the whole name.
    Case-insensitive (ASCII) unless asked."""
    flags = re.DOTALL | (0 if case_sensitive else re.IGNORECASE | re.ASCII)
    if "*" in pattern or "?" in pattern:
        # A run of "*" is one: ".*.*" would backtrack for nothing.
        glob = re.sub(r"\*+", "*", pattern)
        text = "".join({"*": ".*", "?": "."}.get(c) or re.escape(c) for c in glob)
        return re.compile(text, flags).fullmatch, lambda name: False
    literal = re.compile(re.escape(pattern), flags)
    return literal.search, literal.fullmatch


def _handle_search_instances(u, request):
    """The instances, anywhere below the top, whose name ("match": "name")
    or model's name ("model") matches a pattern. Every design is scanned
    once, however many times it's instantiated, and knows how many matches
    there are in it and below it: "total" is exact without visiting each
    occurrence, and the walk that lists the first "limit" only goes down
    where there is one. The names equal to the pattern come first, then the
    other matches: each in tree order, a design's own instances before
    what's inside them. Nothing is kept between searches: the netlist may be
    edited. Mirrors LocalSNLProvider.cpp's buildSearchInstancesResponse()."""
    reply = {"response": "search_response", "results": [], "total": 0}
    if "search_id" in request:
        reply["search_id"] = request["search_id"]
    top = u.getTopDesign()
    pattern = request.get("pattern") or ""
    if top is None or not pattern:
        return [reply]
    matches, is_exactly = name_pattern(pattern, request.get("case_sensitive", False))
    by_model = request.get("match") == "model"
    primitives = request.get("primitives", True)
    limit = request.get("limit", MAX_SEARCH_RESULTS)
    # By design: for the exact matches, then for the others, [its own
    # matching instances, the instances with matches below them, how many
    # matches in all].
    designs = {}

    def matches_in(design):
        key = _design_key(design)
        if key in designs:
            return designs[key]
        ranks = [[[], [], 0], [[], [], 0]]

        def match(instance, primitive=False):
            name = instance.getModel().getName() if by_model else instance.getName()
            # Assigns are left out, as in the tree; asked of matches only.
            if matches(name) and not (primitive and _is_assign_instance(instance)):
                rank = ranks[0 if is_exactly(name) else 1]
                rank[0].append(instance)
                rank[2] += 1

        for instance in design.getNonPrimitiveInstances():
            match(instance)
            for rank, below in zip(ranks, matches_in(instance.getModel())):
                if below[2]:
                    rank[1].append(instance)
                    rank[2] += below[2]
        if primitives:
            for instance in design.getPrimitiveInstances():
                match(instance, primitive=True)
        designs[key] = ranks
        return ranks

    def walk(design, index, names, ids):
        own, inside, _ = matches_in(design)[index]
        for instance in own:
            yield {"path": names + [instance.getName()], "id_path": ids + [instance.getID()],
                   "model_name": instance.getModel().getName()}
        for instance in inside:
            yield from walk(instance.getModel(), index, names + [instance.getName()],
                            ids + [instance.getID()])

    reply["total"] = sum(rank[2] for rank in matches_in(top))
    reply["results"] = list(itertools.islice(
        itertools.chain(walk(top, 0, [], []), walk(top, 1, [], [])), limit))
    return [reply]


# load_top_view: the top design as a sheet -- its ports, and, when it's
# small enough to read, its contents: every top-level net as an
# equipotential-shaped body (top-level ports in "terms", the pins of the
# top's own instances, one level deep, in "occurrences"), so the viewer lays
# it out like any other set of nets, with no frame around it. Nets joined by
# an assign are one body (the viewer hides assigns, as the tree does);
# a body holding a constant net (a tie-off included) carries it as
# "constant"/"constant_sources", as an equipotential does, and is kept with
# a single pin: the constant drives it. Mirrors LocalSNLProvider.cpp's
# buildTopViewResponse().
MAX_TOP_VIEW_INSTANCES = 250


def _is_assign_instance(instance):
    return instance.getModel().isAssign()


def _bit_key(bit_net):
    # A bit net by identity: the raw API hands out a new wrapper per call.
    if isinstance(bit_net, naja.SNLBusNetBit):
        return (bit_net.getBus().getID(), bit_net.getBit())
    return (bit_net.getID(), None)


def top_view_nets(top, parent_path=(), outer=None):
    # `parent_path`: the levels down to `top` ([name, child_id, model_name]
    # each), empty for the top design itself -- prefixed to every
    # occurrence's path.
    bit_nets = []
    index_of = {}
    for net in top.getNets():
        if isinstance(net, naja.SNLBusNet):
            lo, hi = sorted((net.getLSB(), net.getMSB()))
            for b in range(lo, hi + 1):
                bit = net.getBit(b)
                if bit:
                    index_of[_bit_key(bit)] = len(bit_nets)
                    bit_nets.append(bit)
        else:
            index_of[_bit_key(net)] = len(bit_nets)
            bit_nets.append(net)
    # Union-find over the nets an assign joins.
    parent = list(range(len(bit_nets)))

    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i

    for instance in top.getInstances():
        if not _is_assign_instance(instance):
            continue
        first = None
        for inst_term in instance.getInstTerms():
            net = inst_term.getNet()
            index = index_of.get(_bit_key(net)) if net is not None else None
            if index is None:
                continue
            if first is None:
                first = find(index)
            else:
                parent[find(index)] = first
    # Groups in the order of their first net.
    groups = {}
    for i in range(len(bit_nets)):
        groups.setdefault(find(i), []).append(i)
    bodies = []
    for members in groups.values():
        terms, occurrences, sources = [], [], []
        for i in members:
            value = net_constant(bit_nets[i])
            if value is not None:
                sources.append(constant_source_json(list(parent_path), bit_nets[i], value))
            for comp in bit_nets[i].getComponents():
                if isinstance(comp, naja.SNLInstTerm):
                    if not _is_assign_instance(comp.getInstance()):
                        occurrences.append(inst_term_json(parent_path, comp))
                elif isinstance(comp, naja.SNLBitTerm):
                    term = bit_term_json(comp)
                    if outer is not None:
                        term.update(inline_constant_fields(outer.getInstTerm(comp), term["direction"]))
                    terms.append(term)
        # Nothing to wire: under two pins, or a constant driving none.
        if len(terms) + len(occurrences) < (1 if sources else 2):
            continue
        body = {"terms": terms, "occurrences": occurrences}
        values = {s["value"] for s in sources}
        if len(values) == 1:  # as naja's equipotential: none when they disagree
            body["constant"] = values.pop()
        if sources:
            body["constant_sources"] = sources
        bodies.append(body)
    return bodies


def _handle_load_top_view(u, request):
    reply = {"response": "top_view_response", "found": False}
    # Echoed: the viewer's automatic request on load only draws into an
    # empty view.
    if "auto" in request:
        reply["auto"] = request["auto"]
    top = u.getTopDesign()
    if top is None:
        return [reply]
    count = sum(1 for instance in top.getInstances() if not _is_assign_instance(instance))
    max_instances = request.get("max_instances")
    if not isinstance(max_instances, int) or isinstance(max_instances, bool):
        max_instances = MAX_TOP_VIEW_INSTANCES
    contents = bool(request.get("contents", False)) and count <= max(0, max_instances)
    reply.update({
        "found": True,
        "name": top.getName(),
        "ports": bit_terms_json(top, True),
        "instance_count": count,
        "contents": contents,
        "nets": top_view_nets(top) if contents else [],
    })
    return [reply]


def _handle_net_selected(u, request):
    # A notification too: the net the user selected in the schematic (its
    # design's path, "net_id" and "bit", and its "label"; "equipotential":
    # true when selected across the whole hierarchy).
    log.info("Viewer selected net: %s", request.get("label", ""))
    return []


def _handle_value_format_selected(u, request):
    # A notification too: how the user wants a captured value written
    # ("format"), and the "signals" it goes by ("path", "net"). See
    # docs/signal_values.md.
    log.info("Viewer selected value format: %s", request.get("format", ""))
    return []


def _handle_instance_selected(u, request):
    # A notification, not a request: the viewer reports the instance the
    # user selected, by "path" (names) and "id_path". The notebook widget
    # intercepts it (Schematic.selected); elsewhere it's only logged.
    top = u.getTopDesign()
    _, chain = resolve_request_path(top, request) if top else (None, None)
    log.info("Viewer selected instance: %s",
             (display_path(chain) or "<top>") if chain is not None
             else request.get("id_path", request.get("path")))
    return []


# load_instance_view: one hierarchical instance opened in the schematic --
# its contents as nets, the same way load_top_view gives the top's: every
# net of the instance's model as an equipotential-shaped body, the pins of
# its own instances (one level down) in "occurrences", under the instance's
# full path, and the model's ports the net reaches in "terms" (the
# instance's pins, seen from inside). The viewer joins those to the nets
# already drawn at the instance's pins. Contents only up to
# "max_instances", like the top view. Mirrors LocalSNLProvider.cpp's
# buildInstanceViewResponse().
def _handle_load_instance_view(u, request):
    reply = {"response": "instance_view_response",
             "path": list(request.get("path") or []), "found": False}
    if isinstance(request.get("id_path"), list):
        reply["id_path"] = list(request["id_path"])
    top = u.getTopDesign()
    if top is None:
        return [reply]
    design, chain = resolve_request_path(top, request)
    if design is None or not chain:
        return [reply]
    count = sum(1 for instance in design.getInstances() if not _is_assign_instance(instance))
    max_instances = request.get("max_instances")
    if not isinstance(max_instances, int) or isinstance(max_instances, bool):
        max_instances = MAX_TOP_VIEW_INSTANCES
    contents = count <= max(0, max_instances)
    levels = [[inst.getName(), inst.getID(), inst.getModel().getName()] for inst in chain]
    reply.update({
        "path": [inst.getName() for inst in chain],
        "id_path": [inst.getID() for inst in chain],
        "found": True,
        "model": design.getName(),
        "instance_count": count,
        "contents": contents,
        "nets": top_view_nets(design, levels, chain[-1]) if contents else [],
    })
    return [reply]


def _is_id(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def request_term_or_net(design, request, kind):
    """The term or net a get_properties/get_sources/load_source request names
    in `design` (the containing instance's model): by "term_id"/"net_id" when
    given -- the only way to reach an unnamed one (naja's gates for
    SystemVerilog/VHDL operators have unnamed terms) -- else by
    "terminal"/"net", its name. Returns (object or None, label): the label
    names it in the reply's subject ("<pin #id>"/"<net #id>" when unnamed),
    even when it doesn't resolve. Mirrors requestTermOrNet() in
    LocalSNLProvider.cpp."""
    is_term = kind == "term"
    id_key = "term_id" if is_term else "net_id"
    if request.get(id_key) is not None:
        object_id = request[id_key]
        if not _is_id(object_id):
            return None, ""
        unnamed = f"<pin #{object_id}>" if is_term else f"<net #{object_id}>"
        if design is None:
            return None, unnamed
        obj = design.getTermByID(object_id) if is_term else design.getNetByID(object_id)
        return obj, (obj.getName() or unnamed) if obj is not None else unnamed
    name = request.get("terminal" if is_term else "net", "")
    if not isinstance(name, str):
        return None, ""
    if not name or design is None:
        return None, name
    return (design.getTerm(name) if is_term else design.getNet(name)), name


def request_sources(top, request):
    """The source entries of the object a get_sources/load_source request
    names -- same addressing as get_properties: "kind" (instance, term or
    net), the (containing) instance by "id_path"/"path", the term or net by
    "term_id"/"net_id" or "terminal"/"net" (request_term_or_net()) and an
    optional "bit". Returns (subject, entries); entries is [] when
    the object doesn't resolve or has no source information.

    An instance lists its own references (its instantiation, its origins)
    and then its model's definition ("model_declaration"); the top design
    ([]) its definition. A bus bit with no reference of its own lists its
    bus's. Mirrors LocalSNLProvider.cpp's requestSources()."""
    kind = request.get("kind", "instance")
    design, chain = resolve_request_path(top, request)
    if design is None:
        return "", []
    at = display_path(chain)
    if kind in ("term", "net"):
        obj, name = request_term_or_net(design, request, kind)
        subject = f"{at}/{name}" if at else name
        if obj is None:
            return subject, []
        bit = request.get("bit")
        if bit is None:
            return subject, object_sources(obj)
        bus_type = naja.SNLBusTerm if kind == "term" else naja.SNLBusNet
        if not isinstance(obj, bus_type) or not isinstance(bit, int) or isinstance(bit, bool):
            return subject, []
        bit_obj = obj.getBusTermBit(bit) if kind == "term" else obj.getBit(bit)
        if bit_obj is None:
            return subject, []
        return f"{subject}[{bit}]", object_sources(bit_obj) or object_sources(obj)
    if not chain:
        return top.getName(), object_sources(top)
    entries = object_sources(chain[-1])
    model_declaration = design.getSourceDeclaration()
    if model_declaration is not None:
        entries.append(_source_reference_json("model_declaration", model_declaration))
    return at, entries


# Addressing keys of a get_sources/load_source request, echoed in replies so
# the viewer can name the same object again (load_source from the list).
_SOURCE_ADDRESS_KEYS = ("kind", "id_path", "path", "terminal", "net", "term_id", "net_id",
                        "bit")


def _handle_get_sources(u, request):
    top = u.getTopDesign()
    subject, entries = request_sources(top, request) if top else ("", [])
    reply = {"response": "sources_response", "subject": subject, "sources": entries}
    reply.update({k: request[k] for k in _SOURCE_ADDRESS_KEYS if k in request})
    return [reply]


# At most this many instances per get_source_ranges request; past it the rest
# are answered "found": false. Same as LocalSNLProvider.cpp's
# kMaxSourceRangeInstances.
MAX_SOURCE_RANGE_INSTANCES = 5000


def _handle_get_source_ranges(u, request):
    """The origin ranges of many instances in one reply, for the viewer's
    expression grouping: get_source_ranges {"instances": [id_path, ...]}
    answers source_ranges_response {"instances": [{"id_path", "found",
    "origins": [range, ...]}, ...]}, in request order. Origins only (where
    each came from upstream; not the netlist declaration), as ranges
    without their provider/language. An id_path that doesn't resolve, or
    names the top, is "found": false. Mirrors LocalSNLProvider.cpp's
    buildSourceRangesResponse()."""
    top = u.getTopDesign()
    entries = []
    for index, id_path in enumerate(request.get("instances") or []):
        entry = {"id_path": id_path, "found": False}
        entries.append(entry)
        if top is None or index >= MAX_SOURCE_RANGE_INSTANCES or not isinstance(id_path, list):
            continue
        _, chain = resolve_request_path(top, {"id_path": id_path})
        if not chain:
            continue
        entry["found"] = True
        entry["origins"] = [_source_range_json(loc)
                            for loc, _provider, _language, _representation
                            in chain[-1].getSourceOrigins()]
    return [{"response": "source_ranges_response", "instances": entries}]


# A source file is sent whole up to this size; past it (a large gate-level
# netlist, typically) only the lines around the reference are, so a click
# doesn't push hundreds of megabytes to the viewer. Same values as
# LocalSNLProvider.cpp's kMaxSourceBytes/kSourceContextLines.
MAX_SOURCE_BYTES = 4 * 1024 * 1024
SOURCE_CONTEXT_LINES = 500


def _map_prefix(file, prefix, replacement):
    # `file` with a leading `prefix` replaced, at a path boundary only
    # (/a/syn maps /a/syn/x.v, not /a/synth/x.v); None if it doesn't start so.
    if not prefix or not file.startswith(prefix):
        return None
    rest = file[len(prefix):]
    if rest and not prefix.endswith(("/", "\\")) and rest[0] not in "/\\":
        return None
    return replacement + rest


@dataclass(frozen=True)
class SourcePaths:
    """Where the host looks for referenced source files: `roots`, the
    directories relative paths are tried under, and `maps`, (FROM, TO)
    prefix substitutions for paths recorded on another machine (a synthesis
    server's /home/... for a local checkout). See resolve_source_file().
    `loaded_at` (a time.time() value, None: unknown) is when the design was
    loaded: naja recorded its source ranges then, so a file modified later
    is reported "stale" -- its lines may have moved."""
    roots: tuple = ()
    maps: tuple = ()
    loaded_at: float = None


def resolve_source_file(file, source_paths=SourcePaths()):
    """Where to read a referenced source file. First the path through each
    source map whose FROM prefixes it, in order, if a file is there; then an
    absolute path as is; a relative one under the first source root holding
    it, else relative to the current directory. None if no file is there.
    Paths are opaque producer strings (naja's contract): nothing is
    canonicalized, prefixes compare as written. Mirrors
    LocalSNLProvider::resolveSourceFile()."""
    if not file:
        return None
    for prefix, replacement in source_paths.maps:
        mapped = _map_prefix(file, prefix, replacement)
        if mapped is not None and os.path.isfile(mapped):
            return mapped
    if os.path.isabs(file):
        return file if os.path.isfile(file) else None
    for root in source_paths.roots:
        candidate = os.path.join(root, file)
        if os.path.isfile(candidate):
            return candidate
    return file if os.path.isfile(file) else None


GZIP_MAGIC = b"\x1f\x8b"


def open_source_text(path):
    """A source file opened as text, as naja reads its inputs: a
    gzip-compressed file (a netlist loaded as .v.gz) is recognized by its
    content, never its name, and read as the text it holds. Undecodable
    bytes are replaced; line endings are kept."""
    with open(path, "rb") as f:
        compressed = f.read(2) == GZIP_MAGIC
    if compressed:
        return gzip.open(path, "rt", encoding="utf-8", errors="replace", newline="")
    return open(path, "r", encoding="utf-8", errors="replace", newline="")


def read_source_window(path, line, end_line):
    """(text, first_line, truncated): the whole file, or past
    MAX_SOURCE_BYTES the lines within SOURCE_CONTEXT_LINES of
    [line, end_line]. A gzip file is read as its text (open_source_text());
    its size on disk doesn't tell, so the whole text is kept until it proves
    too large. Raises OSError (EOFError for a truncated gzip file) if it
    can't be read. Mirrors LocalSNLProvider.cpp's readSourceText()."""
    first = max(1, line - SOURCE_CONTEXT_LINES)
    last = max(line, end_line) + SOURCE_CONTEXT_LINES
    whole, window, size, too_large = [], [], 0, False
    with open_source_text(path) as f:
        for number, text in enumerate(f, 1):
            if not too_large:
                whole.append(text)
                size += len(text.encode("utf-8"))
                if size > MAX_SOURCE_BYTES:
                    too_large, whole = True, []
            if first <= number <= last:
                window.append(text)
            if too_large and number >= last:
                break
    if too_large:
        return "".join(window), first, True
    return "".join(whole), 1, False


def _handle_load_source(u, request, source_paths=SourcePaths()):
    # The file of one source entry of a design object: the request names the
    # object as get_sources does, plus the entry's "role" (and "index" for an
    # origin). Only files the design references can be read this way -- the
    # viewer never names a path itself.
    top = u.getTopDesign()
    _, entries = request_sources(top, request) if top else ("", [])
    role = request.get("role")
    entry = next((e for e in entries if e["role"] == role
                  and (role != "origin" or e.get("index") == request.get("index"))), None)
    reply = {"response": "source_response", "found": False, "text": "",
             "first_line": 1, "truncated": False}
    if entry is None:
        log.warning("load_source: no %s source reference for %s", role,
                    request.get("id_path", request.get("path")))
        return [reply]
    reply.update({k: v for k, v in entry.items()})
    path = resolve_source_file(entry["file"], source_paths)
    if path is None:
        log.warning("Source file not found: %s", entry["file"])
        return [reply]
    try:
        text, first_line, truncated = read_source_window(path, entry["line"], entry["end_line"])
    except (OSError, EOFError, zlib.error) as e:  # EOFError, zlib.error: a damaged gzip file
        log.warning("Failed to read source file %s: %s", path, e)
        return [reply]
    # "path": where the host read it, for a viewer on the same machine to
    # open it in an editor. "stale": the file changed after the design was
    # loaded, so the reference's lines may not match it any more.
    stale = (source_paths.loaded_at is not None
             and os.path.getmtime(path) > source_paths.loaded_at)
    reply.update({"found": True, "text": text, "first_line": first_line, "truncated": truncated,
                  "path": os.path.abspath(path), "stale": stale})
    return [reply]


# At most this many instances (or declared nets) in a find_source reply, and
# this many wires. Same as LocalSNLProvider.cpp's kMaxFoundObjects and
# kMaxFoundNets.
MAX_FOUND_OBJECTS = 100
MAX_FOUND_NETS = 500


class _SourceLines:
    """Lines of a source file, as find_source names them: which references
    are to them. `file` is a path on this machine, or as the design
    references it. The file itself is never read."""

    def __init__(self, file, line, end_line, source_paths):
        self.line, self.end_line = line, end_line
        self._file, self._paths = file, source_paths
        self.path = resolve_source_file(file, source_paths)
        self._is_file = {}  # by referenced path

    def _matches(self, file):
        if file not in self._is_file:
            path = None if file == self._file or not self.path else (
                resolve_source_file(file, self._paths))
            self._is_file[file] = file == self._file or bool(
                path and os.path.samefile(path, self.path))
        return self._is_file[file]

    @property
    def referenced(self):
        """Whether any reference asked about is to the file, at any line."""
        return any(self._is_file.values())

    @staticmethod
    def _ranges(obj):
        # As object_sources(): the declaration and the origins, else legacy.
        if obj.hasSourceReferences():
            declaration = obj.getSourceDeclaration()
            if declaration is not None:
                yield declaration[0]
            for origin in obj.getSourceOrigins():
                yield origin[0]
        elif obj.hasSourceLoc():
            yield obj.getSourceLoc()

    def span(self, obj):
        """How closely an object comes from these lines: 0 for a range
        within them, the number of lines of the narrowest one reaching past
        them (a flop's always block), None if it has none there."""
        best = None
        for file, first, _, last, _ in self._ranges(obj):
            if not first or not self._matches(file):
                continue
            last = max(first, last)  # an unknown end is 0
            if first > self.end_line or last < self.line:
                continue
            inside = first >= self.line and last <= self.end_line
            span = 0 if inside else last - first + 1
            best = span if best is None else min(best, span)
        return best

    def starts(self, obj):
        """Whether a range of the object starts on these lines."""
        return any(self.line <= first <= self.end_line and self._matches(file)
                   for file, first, *_ in self._ranges(obj))


def _reachable_designs(top):
    # Every design below the top once, a design before those it instantiates.
    designs, seen = [top], {_design_key(top)}
    for design in designs:
        for instance in design.getNonPrimitiveInstances():
            model = instance.getModel()
            if _design_key(model) not in seen:
                seen.add(_design_key(model))
                designs.append(model)
    return designs


def _occurrences(top, own):
    """(total, iterator): the occurrences below the top of objects given per
    design (`own`: _design_key() -> list), each as (instances down to its
    design, object); a design's own before those inside its instances. The
    total costs no walk of them."""
    counts = {}

    def count(design):
        key = _design_key(design)
        if key not in counts:
            counts[key] = len(own.get(key, ())) + sum(
                count(instance.getModel()) for instance in design.getNonPrimitiveInstances())
        return counts[key]

    def walk(design, chain):
        for obj in own.get(_design_key(design), ()):
            yield chain, obj
        for instance in design.getNonPrimitiveInstances():
            if count(instance.getModel()):
                yield from walk(instance.getModel(), chain + [instance])

    return count(top), walk(top, [])


def _narrowest(lines, designs, objects):
    # Per design, those of objects(design) that come the most closely from
    # the lines (_SourceLines.span()).
    best, found = None, {}
    for design in designs:
        for obj in objects(design):
            span = lines.span(obj)
            if span is None or (best is not None and span > best):
                continue
            if best is None or span < best:
                best, found = span, {}
            found.setdefault(_design_key(design), []).append(obj)
    return found


def _wires_between(top, chains):
    """The wires from the outputs of the instances (each the last of its
    chain) to each other's inputs, as a trace's nets: drivers, and only the
    receivers among them."""
    leaves = {tuple(inst.getID() for inst in chain): chain for chain in chains}
    done, nets = set(), []
    for ids, chain in leaves.items():
        parent = get_path(top, ids[:-1])
        for term in chain[-1].getModel().getBitTerms():
            if wire_direction(term)[0] == 0 or ids + term_key(term) in done:
                continue
            inst_term = chain[-1].getInstTerm(term)
            if inst_term.getNet() is None:
                continue
            equipotential = equipotential_with_graph(naja.SNLOccurrence(parent, inst_term))
            sinks = set()
            for occ in equipotential.getInstTermOccurrences():
                key = occurrence_key(occ)
                instance_ids = key[0] + (key[1],)
                if instance_ids not in leaves:
                    continue
                if wire_direction(occ.getInstTerm().getBitTerm())[0] == 0:
                    sinks.add(key)
                else:
                    done.add(instance_ids + key[2])
            if sinks:
                nets.append(equipotential_to_json(equipotential, sinks))
                if len(nets) == MAX_FOUND_NETS:
                    return nets
    return nets


def _declared_nets(top, found):
    """The equipotentials of nets, given as (instances down to the design,
    net): each once, whole."""
    keys, bodies = set(), []
    for chain, net in found:
        path = get_path(top, [inst.getID() for inst in chain])
        for bit in net.getBits() if isinstance(net, naja.SNLBusNet) else [net]:
            component = next(iter(bit.getComponents()), None)
            if component is None:
                continue
            if isinstance(component, naja.SNLInstTerm):
                start = naja.SNLOccurrence(path, component)
            elif chain:  # a port of the design: its instance's pin
                start = naja.SNLOccurrence(path.getHeadPath(), chain[-1].getInstTerm(component))
            else:
                start = component
            equipotential = equipotential_with_graph(start)
            key = equipotential_key(equipotential)
            if key in keys:
                continue
            keys.add(key)
            bodies.append(equipotential_to_json(equipotential))
            if len(bodies) == MAX_FOUND_NETS:
                return bodies
    return bodies


def _handle_find_source(u, request, source_paths=SourcePaths()):
    """What lines of a source file became in the design, ready to draw: the
    reverse of get_sources. find_source {"file", "line", "end_line", "add"}
    ("add": kept for the viewer, to add to what it shows) answers
    find_source_response with, the first of these there is:

    - "kind": "instance": the instances written on these lines or made from
      them, those whose source range fits the lines the most closely: the
      operators of the expression on a line rather than the flops of the
      always block around it, the flops where there's nothing narrower;
    - else the instances of a module whose definition starts there;
    - "kind": "net": else the nets declared there.

    "instances" are boxes as instance_resolved's, "nets" the wires between
    them, or the declared nets whole; "total" counts the instances (or
    declared nets) over the whole hierarchy, of which the first
    MAX_FOUND_OBJECTS are sent. "referenced": the design has something from
    this file; "stale": it changed after the design was loaded, so the lines
    may have moved. Mirrors LocalSNLProvider.cpp's
    buildFindSourceResponse()."""
    reply = {"response": "find_source_response", "total": 0, "instances": [], "nets": [],
             "referenced": False, "stale": False}
    reply.update({k: request[k] for k in ("file", "line", "end_line", "add") if k in request})
    top = u.getTopDesign()
    file, line = request.get("file"), request.get("line")
    end_line = request.get("end_line", line)
    if top is None or not file or not _is_id(line) or not _is_id(end_line) or line < 1:
        return [reply]
    lines = _SourceLines(file, line, max(line, end_line), source_paths)
    if lines.path and source_paths.loaded_at is not None:
        reply["stale"] = os.path.getmtime(lines.path) > source_paths.loaded_at
    designs = _reachable_designs(top)

    kind = "instance"
    found = _narrowest(lines, designs, lambda design: (
        i for i in design.getInstances() if not _is_assign_instance(i)))
    if not found:
        defined = {_design_key(d) for d in designs if lines.starts(d)}
        for design in designs if defined else []:
            own = [i for i in design.getNonPrimitiveInstances()
                   if _design_key(i.getModel()) in defined]
            if own:
                found[_design_key(design)] = own
    if not found:
        kind = "net"
        found = _narrowest(lines, designs, lambda design: (
            n for n in design.getNets() if n.getName()))
    reply["referenced"] = lines.referenced
    if not found:
        return [reply]
    reply["kind"] = kind
    reply["total"], occurrences = _occurrences(top, found)
    sent = list(itertools.islice(occurrences, MAX_FOUND_OBJECTS))
    if kind == "net":
        reply["nets"] = _declared_nets(top, sent)
    else:
        chains = [chain + [instance] for chain, instance in sent]
        reply["instances"] = [instance_box_json(chain) for chain in chains]
        reply["nets"] = _wires_between(top, chains)
    return [reply]


def _handle_get_properties(u, request):
    kind = request.get("kind", "instance")
    properties = []
    subject = ""

    top = u.getTopDesign()
    if top is None:
        log.warning("get_properties: no design loaded")
    else:
        design, chain = resolve_request_path(top, request)
        at = display_path(chain) if chain else ""
        if design is None:
            log.warning("get_properties: could not resolve instance path %s",
                        request.get("id_path", request.get("path")))
        elif kind == "term":
            term, terminal = request_term_or_net(design, request, kind)
            subject = f"{at}/{terminal}" if at else terminal
            if term is not None:
                bit_arg = request.get("bit")
                if bit_arg is not None:
                    bit = (term.getBusTermBit(bit_arg)
                           if isinstance(term, naja.SNLBusTerm) else None)
                    if bit is not None:
                        properties = [
                            {"name": "Name", "value": bit.getName()},
                            {"name": "Direction", "value": direction_label(bit)},
                            {"name": "Bit", "value": str(bit.getBit())},
                        ]
                else:
                    properties = [
                        {"name": "Name", "value": term.getName()},
                        {"name": "Direction", "value": direction_label(term)},
                    ]
                    if isinstance(term, naja.SNLBusTerm):
                        properties.append({"name": "MSB", "value": str(term.getMSB())})
                        properties.append({"name": "LSB", "value": str(term.getLSB())})
        elif kind == "net":
            net, net_name = request_term_or_net(design, request, kind)
            subject = f"{at}/{net_name}" if at else net_name
            if net is not None:
                bit_arg = request.get("bit")
                if bit_arg is not None:
                    bit = (net.getBit(bit_arg)
                           if isinstance(net, naja.SNLBusNet) else None)
                    if bit is not None:
                        properties = [
                            {"name": "Name", "value": bit.getName()},
                            {"name": "Bit", "value": str(bit.getBit())},
                        ]
                else:
                    properties = [
                        {"name": "Name", "value": net.getName()},
                    ]
                    if isinstance(net, naja.SNLBusNet):
                        properties.append({"name": "MSB", "value": str(net.getMSB())})
                        properties.append({"name": "LSB", "value": str(net.getLSB())})
        else:  # "instance"
            if not chain:
                subject = top.getName()
                properties = [
                    {"name": "Name", "value": subject},
                    {"name": "Type", "value": "Top Design"},
                ]
            else:
                instance = chain[-1]
                subject = display_name(instance)
                model = instance.getModel()
                properties = [
                    {"name": "Name", "value": instance.getName()},  # "" when anonymous
                    {"name": "ID", "value": str(instance.getID())},
                    {"name": "Model", "value": model.getName() if model else ""},
                    {"name": "Type", "value": instance_type_label(model)},
                ]

    return [{
        "response": "properties_response",
        "subject": subject,
        "properties": properties
    }]


_HANDLERS = {
    "load_root": _handle_load_root,
    "load_instance": _handle_design_request,
    "load_primitives": _handle_design_request,
    "load_instances": _handle_design_request,
    "load_terms": _handle_design_request,
    "load_nets": _handle_design_request,
    "load_equipotential": _handle_load_equipotential,
    "trace_driver": _handle_trace_driver,
    "trace_path": _handle_trace_path,
    "expand_instance_terms": _handle_expand_instance_terms,
    "get_sources": _handle_get_sources,
    "get_source_ranges": _handle_get_source_ranges,
    "get_properties": _handle_get_properties,
    "resolve_instance": _handle_resolve_instance,
    "search_instances": _handle_search_instances,
    "load_top_view": _handle_load_top_view,
    "load_instance_view": _handle_load_instance_view,
    "instance_selected": _handle_instance_selected,
    "net_selected": _handle_net_selected,
    "value_format_selected": _handle_value_format_selected,
}
# Those that look for source files, so take the SourcePaths too.
_SOURCE_FILE_HANDLERS = {
    "load_source": _handle_load_source,
    "find_source": _handle_find_source,
}


def handle_request(request, source_paths=SourcePaths()):
    """Answer one decoded viewer request.

    Returns the list of response messages (dicts) to send back, in order.
    Transport-agnostic: the WebSocket server, the stdio server and the
    notebook widget all wrap this. `source_paths`: where referenced source
    files are looked up (SourcePaths, see resolve_source_file()).
    """
    req_type = request.get("request")
    handler = _HANDLERS.get(req_type)
    if req_type in _SOURCE_FILE_HANDLERS:
        handler = functools.partial(_SOURCE_FILE_HANDLERS[req_type], source_paths=source_paths)
    if handler is None:
        log.warning("Unknown request type: %s", req_type)
        return []
    u = naja.NLUniverse.get()
    if u is None:
        # Nothing loaded yet (e.g. a widget shown before any netlist cell ran).
        return _error("root_response") if req_type == "load_root" else []
    facts = _request_facts.set({})
    try:
        return handler(u, request)
    except Exception:
        # One bad request must not take the connection/widget down with it.
        log.exception("Error while handling %s request", req_type)
        return []
    finally:
        _request_facts.reset(facts)


def handle_message(message):
    """Same as handle_request(), on a JSON string; returns JSON strings."""
    return [json.dumps(r) for r in handle_request(json.loads(message))]


def instance_id_path(instance):
    # The id path (top excluded) of a naja SNLPath, or of a najaeda
    # netlist.Instance (read through its pathIDs, without using netlist);
    # None for anything else.
    if isinstance(instance, naja.SNLPath):
        return list(instance.getInstanceIDs())
    ids = getattr(instance, "pathIDs", None)
    return list(ids) if ids is not None else None


def _instance_name_path(ids):
    # Instance names down an id path, "" for anonymous levels.
    universe = naja.NLUniverse.get()
    design = universe.getTopDesign() if universe else None
    names = []
    for inst_id in ids:
        inst = design.getInstanceByID(inst_id) if design else None
        if inst is None:
            raise ValueError(f"instance id path {ids} does not resolve in the loaded design")
        names.append(inst.getName())
        design = inst.getModel()
    return names


def _diagnosis_item(item):
    # An item whose "path" is a naja SNLPath (or a najaeda netlist.Instance)
    # gets its id_path (what the viewer matches first) and the matching name
    # path.
    ids = instance_id_path(item.get("path"))
    if ids is None:
        return item
    return {**item, "path": _instance_name_path(ids), "id_path": ids}


def diagnosis_response(items):
    """Build a diagnosis_response push message from a list of diagnosis
    items (dicts with kind/path/id_path/terminal/term_id/bit/severity/
    message/source), or from a {"items": [...]} document as File > Load
    Diagnosis JSON... accepts. An item names its instance by "id_path"
    (instance ids, preferred) and/or "path" (instance names); "path" may
    also be a naja SNLPath or a najaeda netlist.Instance, turned into both
    here. A "net" item names its pin by "term_id" (preferred: an unnamed
    term's only name, with an optional "bit") or "terminal"."""
    if isinstance(items, dict):
        items = items.get("items", [])
    return {"response": "diagnosis_response", "items": [_diagnosis_item(i) for i in items]}


STYLE_KINDS = ("instance", "net", "term")
_STYLE_KEYS = {"kind", "path", "id_path", "terminal", "term_id", "bit", "color", "width",
               "fill", "label"}


def style_color(color):
    """Normalize a style color -- "#rrggbb", "#rrggbbaa", or an (r, g, b)
    or (r, g, b, a) tuple of 0-255 ints -- to "#rrggbb" ("#rrggbbaa" when
    not opaque). Unlike trace colors any color is accepted: a style is the
    host's deliberate choice. Raises ValueError (TypeError) otherwise."""
    if isinstance(color, str):
        hexa = color[1:] if color.startswith("#") else color
        if len(hexa) not in (6, 8) or any(c not in "0123456789abcdefABCDEF" for c in hexa):
            raise ValueError(f"expected a color as '#rrggbb' or '#rrggbbaa', got {color!r}")
        channels = [int(hexa[i:i + 2], 16) for i in range(0, len(hexa), 2)]
    elif isinstance(color, (tuple, list)) and len(color) in (3, 4) and all(
            isinstance(c, int) and not isinstance(c, bool) and 0 <= c <= 255 for c in color):
        channels = list(color)
    else:
        raise TypeError(f"expected a color as '#rrggbb[aa]' or (r, g, b[, a]), got {color!r}")
    if len(channels) == 4 and channels[3] == 255:
        channels = channels[:3]
    return "#" + "".join("%02x" % c for c in channels)


def _style_item(item):
    # One style item, checked and normalized; its "path" may be a naja
    # SNLPath or a najaeda netlist.Instance, as a diagnosis item's.
    if not isinstance(item, dict):
        raise TypeError(f"a style item is a dict, got {type(item).__name__}")
    unknown = set(item) - _STYLE_KEYS
    if unknown:
        raise ValueError(f"unknown style item key(s) {sorted(unknown)} in {item!r}")
    kind = item.get("kind", "instance")
    if kind not in STYLE_KINDS:
        raise ValueError(f"style item kind must be one of {STYLE_KINDS}, got {kind!r}")
    out = {"kind": kind}
    ids = instance_id_path(item.get("path"))
    if ids is not None:
        out["id_path"], out["path"] = ids, _instance_name_path(ids)
    else:
        if "path" in item:
            if isinstance(item["path"], str) or not all(isinstance(n, str) for n in item["path"]):
                raise ValueError(f"a style item path is a list of instance names, "
                                 f"got {item['path']!r}")
            out["path"] = list(item["path"])
        if "id_path" in item:
            if not all(isinstance(i, int) and not isinstance(i, bool) and i >= 0
                       for i in item["id_path"]):
                raise ValueError(f"an id_path is a list of instance ids, got {item['id_path']!r}")
            out["id_path"] = list(item["id_path"])
    if "id_path" not in out and "" in out.get("path", []):
        raise ValueError(f"an anonymous instance needs an id_path: {item!r}")
    if kind != "instance":
        if "terminal" in item:
            out["terminal"] = str(item["terminal"])
        if item.get("term_id") is not None:
            out["term_id"] = int(item["term_id"])
        if not out.get("terminal") and "term_id" not in out:
            raise ValueError(f"a {kind} style item names its pin: give terminal or term_id ({item!r})")
        if item.get("bit") is not None:
            out["bit"] = int(item["bit"])
    for key in ("color", "fill"):
        if item.get(key) is not None:
            out[key] = style_color(item[key])
    if item.get("width") is not None:
        width = float(item["width"])
        if not width > 0:
            raise ValueError(f"a style width is a positive number, got {item['width']!r}")
        out["width"] = width
    if item.get("label") is not None:
        out["label"] = str(item["label"])
    return out


def style_response(items):
    """Build a style_response push message: host styling drawn over the
    loaded netlist -- the viewer keeps it until the next one or the next
    root load. `items` is a list of dicts (or a {"items": [...]} document,
    as `--style` files hold), each:

    - "kind": "instance" | "net" | "term" (default "instance");
    - "id_path" and/or "path": the instance, or the instance containing
      the pin ([] = a top-level port), as diagnosis items name them --
      "path" may also be a naja SNLPath or a najaeda netlist.Instance;
    - "terminal" (base name) or "term_id", and "bit" (absent: every bit):
      the pin, for "net" and "term" items;
    - "color": a net's wires, an instance's outline, a pin's tick;
      "width": its stroke width (SVG px at 1x zoom); "fill": an instance's
      fill (a "#rrggbbaa" one tints the default fill); "label": drawn
      instead of an instance's or pin's name, or on a net's wire.

    A "net" item styles the whole net through its pin. Several items on
    the same object merge in order. Diagnosis colors win over styles, and
    styles over trace colors. Raises ValueError (TypeError) for a malformed
    item, rather than pushing something the viewer would skip."""
    if isinstance(items, dict):
        items = items.get("items", [])
    return {"response": "style_response", "items": [_style_item(i) for i in items]}


def focus_instance(path=None, id_path=None, *, add=False):
    """Build a focus_instance push message: the viewer resolves the instance
    -- by `id_path` (a list of instance ids, top excluded) when given, else
    by `path` (a list of instance names); [] = the top design -- reveals and
    selects it in the tree, and draws it alone in the schematic. With
    add=True (needs `id_path`) its box is added to what the schematic shows
    instead, and nothing is selected: how render.py draws several
    instances."""
    message = {"response": "focus_instance",
               "path": [str(name) for name in (path or [])]}
    if id_path is not None:
        message["id_path"] = [int(i) for i in id_path]
    if add:
        message["add"] = True
    return message


def design_changed():
    """Build a design_changed push message: the design behind the viewer was
    replaced or edited, so the viewer drops its tree, schematic, diagnoses
    and selection and loads the root again. The sender stamps it with the
    new design generation (see session.ViewerSession): the viewer then
    ignores messages for any other generation, and stamps its own requests
    with it."""
    return {"response": "design_changed"}


def export_svg():
    """Build an export_svg push message: the viewer answers, once its
    schematic shows something, with an svg_exported notification carrying
    the schematic as SVG (the whole sheet, as File > Export Schematic as
    SVG... saves it). session.ViewerSession intercepts that answer."""
    return {"response": "export_svg"}


def export_png(scale=1.0):
    """Build an export_png push message: the viewer answers, once its
    schematic shows something, with a png_exported notification carrying
    the same drawing as export_svg's, as PNG bytes in base64, `scale`
    pixels per SVG pixel (every stroke, radius and font size scaled with
    it). render.py intercepts that answer."""
    if isinstance(scale, bool) or not isinstance(scale, (int, float)) or not 0 < scale <= 64:
        raise ValueError(f"scale: expected a number in (0, 64], got {scale!r}")
    return {"response": "export_png", "scale": float(scale)}


INSTANCE_LABELS = ("name", "model", "both")
FANOUT_GROUP_BY = ("model", "hierarchy", "role", "pin")
# What a viewer draws with until told otherwise (ViewOptions in the C++).
DEFAULT_VIEW_OPTIONS = {"instance_label": "name", "sink_rows": 8, "max_sinks": 32,
                        "group_by": "model", "convergence_outline": True,
                        "group_expressions": False, "hide_ui_glyphs": False, "title": "",
                        "caption": "", "legend": False}
# The keys only exported drawings (SVG, PNG) show, never the canvas.
EXPORT_DECORATIONS = ("hide_ui_glyphs", "title", "caption", "legend")


def view_options(options=None, **kwargs):
    """Build a view_options push message: how the viewer draws the
    schematic (not what it shows), kept until changed -- a root load
    doesn't reset it. `options` (a dict) and keyword arguments name any of:

    - "instance_label": "name" (the instance name above a box, the
      default), "model" (its cell model under it, no name) or "both";
    - "sink_rows": a column holding more sinks (boxes nothing shown is
      driven by) than this is wrapped into a grid of columns (default 8;
      0: never);
    - "max_sinks": a net with more instance sinks than this draws the first
      ones (in natural name order) and gathers the rest into summary boxes
      ("DFF x812") that expand when clicked; its driver, and a sink shown
      for another reason, are always drawn (default 32, applied when not
      given; 0 turns summaries off: every sink drawn);
    - "group_by": how the gathered sinks are grouped: "model" (the
      default), "hierarchy" (the module holding them), "role" (the
      receiving pin's naja role, SNLBitTerm.getRole(): "clock x812",
      "reset x40", "enable x8", "data x165" for the rest) or "pin" (the
      receiving pin's name, clock pins together);
    - "convergence_outline": a box two or more visible traces go through
      is outlined in near-black (default True; never a box a style
      names); False draws no such outline;
    - "group_expressions": True draws the operators one RTL statement was
      lowered to as one box per expression, from the source ranges the
      frontend recorded on them (the viewer asks for them in one
      get_source_ranges request), each expanded in place on request
      (default False).

    And the export decorations, shown only in exported drawings (SVG and
    PNG, never on the canvas):

    - "title" / "caption": text in a band above / below the drawing
      ("" = none, the default; "\\n" breaks lines);
    - "legend": True adds a swatch and label below the drawing for each
      visible trace (show_net(), Trace to Driver) and each net a style
      labels (default False);
    - "hide_ui_glyphs": True leaves out what only means something to a
      viewer's user: the "more pins" dots of a partial box and the hollow
      stubs of open pins (default False).

    Keys left out (or None) keep the viewer's current value. Raises
    ValueError for a bad value, TypeError for an unknown key."""
    merged = dict(options or {})
    merged.update(kwargs)
    unknown = set(merged) - set(DEFAULT_VIEW_OPTIONS)
    if unknown:
        raise TypeError(f"unknown view options {sorted(unknown)}: expected "
                        f"{sorted(DEFAULT_VIEW_OPTIONS)}")
    message = {"response": "view_options"}
    for key, value in merged.items():
        if value is None:
            continue
        if key == "instance_label" and value not in INSTANCE_LABELS:
            raise ValueError(f"instance_label: expected one of {INSTANCE_LABELS}, got {value!r}")
        if key == "group_by" and value not in FANOUT_GROUP_BY:
            raise ValueError(f"group_by: expected one of {FANOUT_GROUP_BY}, got {value!r}")
        if key in ("sink_rows", "max_sinks") and (
                isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 1000000):
            raise ValueError(f"{key}: expected a count (0 = no limit), got {value!r}")
        if key in ("hide_ui_glyphs", "legend", "convergence_outline", "group_expressions") and \
                not isinstance(value, bool):
            raise ValueError(f"{key}: expected True or False, got {value!r}")
        if key in ("title", "caption") and not isinstance(value, str):
            raise ValueError(f"{key}: expected a string, got {value!r}")
        message[key] = value
    return message


def show_net(id_path, term_id, bit=None, *, bits=None, path=None, label=None, color=None, add=True,
             trace=False):
    """Build a show_net push message: the viewer draws the net on a pin as
    a colored one-net trace, as the tree's Show Equipotential does. The pin
    is term `term_id` (bit `bit` of a bus) of the instance at `id_path`
    (instance ids, top excluded; [] = a top-level port); `path`, the same
    instance's names, is for display only. `label` names the trace in the
    Traces tab, `color` ("#rrggbb") overrides its palette color, and with
    add=False the viewer clears the schematic first. The viewer asks for the
    net with load_equipotential, as for any other pin -- or, with
    trace=True, for the pin's whole fan-in cone with trace_driver, as the
    tree's Trace to Driver does (one trace, one color)."""
    message = {"response": "show_net",
               "id_path": [int(i) for i in id_path],
               "term_id": int(term_id),
               "add": bool(add)}
    if path is not None:
        message["path"] = [str(name) for name in path]
    if bit is not None:
        message["bit"] = int(bit)
    if bits is not None:
        message["bits"] = list(bits)
    if label is not None:
        message["label"] = str(label)
    if color is not None:
        message["color"] = str(color)
    if trace:
        message["trace"] = True
    return message
