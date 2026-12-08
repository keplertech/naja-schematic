"""Captured signal changes and explicit schematic bindings, independent of a viewer."""
import bisect
from dataclasses import dataclass


def _time(value):
    if isinstance(value, bool) or not isinstance(value, int) or value < 0:
        raise ValueError("time must be a non-negative integer")
    return value


def _copy_address(value):
    # Copy address containers while preserving opaque live netlist handles.
    if isinstance(value, dict):
        return {key: _copy_address(item) for key, item in value.items()}
    if isinstance(value, list):
        return [_copy_address(item) for item in value]
    if isinstance(value, tuple):
        return tuple(_copy_address(item) for item in value)
    return value


@dataclass(frozen=True)
class _Signal:
    width: int
    msb: int
    lsb: int
    times: tuple
    values: tuple

    def at(self, time, bit):
        if bit is not None and not min(self.msb, self.lsb) <= bit <= max(self.msb, self.lsb):
            raise ValueError(f"signal bit {bit} is outside [{self.msb}:{self.lsb}]")
        index = bisect.bisect_right(self.times, time) - 1
        if index < 0:
            return None
        value = self.values[index]
        if bit is None:
            return value
        offset = self.msb - bit if self.msb >= self.lsb else bit - self.msb
        return value[offset]


class SignalTrace:
    """Immutable captured signals with explicit pin bindings.

    `signals` maps IDs to {width, changes: [(integer_time, binary_string), ...]}.
    Values are MSB first, with 0/1/X/Z preserved. Optional msb/lsb describe
    the declared range (default width-1:0). Transitions must be strictly ordered.

    `bindings` names a signal and a net's pin: target as show_net() takes it,
    or path/id_path + terminal/term_id + optional bit. Optional signal_bit
    slices a vector for a scalar pin; otherwise a bus pin uses its bit index.
    Optional reference names another signal of the same width and range.
    A label replaces the signal ID in the annotation. No names are guessed.

    response() resolves bindings against the current design. Attach this to a
    ViewerServer with attach_trace(), then select times using set_time().
    Before the first transition a value is unavailable, distinct from X.
    """

    def __init__(self, signals, bindings, *, unit="ps"):
        if unit not in ("fs", "ps", "ns", "us", "ms", "s", "tick"):
            raise ValueError("unit must be fs, ps, ns, us, ms, s or tick")
        self._unit = unit
        self._signals = {}
        if not isinstance(signals, dict):
            raise TypeError("signals must be a mapping")
        for name, spec in signals.items():
            if not isinstance(name, str) or not name:
                raise ValueError("signal IDs must be nonempty strings")
            if not isinstance(spec, dict) or not {"width", "changes"} <= spec.keys():
                raise ValueError(f"signal {name}: width and changes are required")
            width = spec["width"]
            if isinstance(width, bool) or not isinstance(width, int) or width <= 0:
                raise ValueError(f"signal {name}: width must be a positive integer")
            msb, lsb = spec.get("msb", width - 1), spec.get("lsb", 0)
            if any(isinstance(v, bool) or not isinstance(v, int) for v in (msb, lsb)) or abs(msb-lsb)+1 != width:
                raise ValueError(f"signal {name}: range must match width")
            times, values = [], []
            for time, value in spec["changes"]:
                _time(time)
                if times and time <= times[-1]:
                    raise ValueError(f"signal {name}: changes must be strictly ordered")
                if not isinstance(value, str) or len(value) != width or set(value.upper()) - set("01XZ"):
                    raise ValueError(f"signal {name}: expected {width} bits of 0/1/X/Z")
                times.append(time)
                values.append(value.upper())
            self._signals[name] = _Signal(width, msb, lsb, tuple(times), tuple(values))
        self._bindings = tuple(_copy_address(binding) for binding in bindings)
        allowed = {"signal", "reference", "signal_bit", "label", "target", "path", "id_path", "terminal", "term_id", "bit"}
        for binding in self._bindings:
            if not isinstance(binding, dict):
                raise ValueError("each binding must be a mapping")
            if "target" in binding and set(binding) & {"path", "id_path", "terminal", "term_id", "bit"}:
                raise ValueError("use target or explicit address fields, not both")
            if set(binding) - allowed:
                raise ValueError(f"unknown binding fields: {sorted(set(binding)-allowed)}")
            if binding.get("signal") not in self._signals:
                raise ValueError(f"unknown signal {binding.get('signal')!r}")
            if "label" in binding and not isinstance(binding["label"], str):
                raise ValueError("binding label must be a string")
            if "signal_bit" in binding and (isinstance(binding["signal_bit"], bool) or not isinstance(binding["signal_bit"], int)):
                raise ValueError("signal_bit must be an integer")
            if "reference" in binding:
                signal, reference = self._signals[binding["signal"]], self._signals.get(binding["reference"])
                if reference is None or (signal.width, signal.msb, signal.lsb) != (reference.width, reference.msb, reference.lsb):
                    raise ValueError("reference must name a signal with the same width and range")

    @property
    def unit(self):
        return self._unit

    def value_at(self, signal, time, *, bit=None):
        """Sample a signal at/before time, or None before its first transition."""
        _time(time)
        if bit is not None and (isinstance(bit, bool) or not isinstance(bit, int)):
            raise ValueError("bit must be an integer")
        return self._signals[signal].at(time, bit)

    def response(self, time, *, previous_time=None):
        """Resolved signal_values_response; timestamps are decimal strings on the wire.

        A selected time is a sample, not a simulator step. `previous_time`
        optionally marks values that changed between two selected times.
        A missing sample is never treated as zero or as a known mismatch.
        """
        from . import protocol, session
        from najaeda import naja
        _time(time)
        if previous_time is not None:
            _time(previous_time)
        items, occupied = [], set()
        for binding in self._bindings:
            name, signal = binding["signal"], self._signals[binding["signal"]]
            address = session.style_target("net", binding["target"]) if "target" in binding else {
                k: binding[k] for k in ("path", "id_path", "terminal", "term_id", "bit") if k in binding}
            # Reuse the host's address validation and the canonical leaf driver,
            # so an annotation survives tracing the net from any of its pins.
            address = protocol.style_response([{"kind": "net", **address}])["items"][0]
            for ids, term, pin_bit in session._style_pin_terms(address, f"signal {name}"):
                if not isinstance(term, naja.SNLBusTerm) and "bit" in address:
                    raise ValueError(f"signal {name}: scalar pin cannot select a bit")
                if isinstance(term, naja.SNLBusTerm) and term.getBusTermBit(pin_bit) is None:
                    raise ValueError(f"signal {name}: pin bit {pin_bit} does not exist")
                bit = binding.get("signal_bit", pin_bit if signal.width > 1 else None)
                if signal.width > 1 and bit is None:
                    raise ValueError(f"signal {name}: vector on a scalar pin needs signal_bit")
                # Check the range even before a signal's first transition.
                if bit is not None and not min(signal.msb, signal.lsb) <= bit <= max(signal.msb, signal.lsb):
                    raise ValueError(f"signal {name}: signal_bit outside declared range")
                driver_ids, driver = session._net_driver_pin(ids, term, pin_bit, f"signal {name}")
                driver_bit = driver.getBit() if isinstance(driver, naja.SNLBusTermBit) else None
                key = (tuple(driver_ids), driver.getID(), driver_bit)
                if key in occupied:
                    raise ValueError("several bindings name the same net; provide one explicit binding")
                occupied.add(key)
                value = signal.at(time, bit)
                item = dict(id_path=driver_ids, path=session.ids_to_names(driver_ids),
                            term_id=driver.getID(), value=value,
                            label=binding.get("label", name + (f"[{bit}]" if bit is not None else "")))
                if driver_bit is not None:
                    item["bit"] = driver_bit
                if "reference" in binding:
                    item["reference"] = self._signals[binding["reference"]].at(time, bit)
                previous = signal.at(previous_time, bit) if previous_time is not None else None
                item["changed"] = previous is not None and value is not None and previous != value
                items.append(item)
        return dict(response="signal_values_response", time=str(time), unit=self.unit, items=items)
