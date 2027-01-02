"""A static timing engine as a long-lived child process, driven through its
Tcl shell: the only file that knows which engine answers.

The engine is never linked or imported: commands go to its stdin, and its
answers come back on stdout up to a marker line. Times are in ns.
"""

import json
import re
import subprocess
import threading

_END = "<<naja-timing-end>>"
_ERROR = "<<naja-timing-error>>"

_PROCS = r"""
proc nt_constrain {clock period} {
  create_clock -name $clock -period $period [get_ports $clock]
  set_input_delay [expr {$period * 0.2}] -clock $clock [all_inputs -no_clocks]
  set_output_delay [expr {$period * 0.2}] -clock $clock [all_outputs]
}
"""


class EngineError(RuntimeError):
    pass


def tcl_word(text):
    """`text` as one Tcl word, nothing in it substituted."""
    return '"' + re.sub(r'([\\"$\[\]{};])', r"\\\1", text) + '"'


class TimingEngine:
    def __init__(self, executable, liberty, verilog, top):
        self._lock = threading.Lock()
        self._process = subprocess.Popen(
            [executable, "-no_init", "-no_splash"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.command(_PROCS)
        for path in liberty:
            self.command(f"read_liberty {tcl_word(str(path))}")
        self.command(f"read_verilog {tcl_word(str(verilog))}")
        self.command(f"link_design {tcl_word(top)}")

    def command(self, tcl):
        """Run `tcl`; returns its result, raises EngineError with its message."""
        script = (f"if {{[catch {{{tcl}\n}} nt_result]}} {{ puts {{{_ERROR}}} }}\n"
                  f"puts $nt_result\nputs {{{_END}}}\nflush stdout\n")
        with self._lock:
            try:
                self._process.stdin.write(script)
                self._process.stdin.flush()
            except BrokenPipeError:
                raise EngineError("the timing engine has exited") from None
            lines = []
            for line in self._process.stdout:
                if line.rstrip("\n") == _END:
                    break
                lines.append(line)
            else:
                raise EngineError("the timing engine exited: " + "".join(lines).strip())
        text = "".join(lines)
        # Anything before the marker is what the command printed on the way.
        if _ERROR + "\n" in text:
            raise EngineError(text.split(_ERROR + "\n", 1)[1].strip())
        return text.strip()

    def close(self):
        self._process.stdin.close()
        try:
            self._process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self._process.kill()

    def constrain(self, clock, period):
        self.command(f"nt_constrain {tcl_word(clock)} {float(period)}")

    def paths(self, count):
        """The `count` worst setup paths, one per endpoint, worst first, as
        naja-schematic's timing paths (docs/timing_paths.md): the engine's
        JSON report, its times turned to ns, its pins' names as they are."""
        text = self.command("with_output_to_variable nt_out { report_checks -path_delay max "
                            f"-group_path_count {int(count)} -unique_paths_to_endpoint "
                            "-format json -digits 5 }\nset nt_out")
        # Names are written as they are, so a backslash in one is literal.
        checks = json.loads(text[text.index("{"):].replace("\\", "\\\\"))["checks"]
        paths = []
        for check in checks:
            if "slack" not in check:
                continue
            points = []
            # The clock pin of the register the path starts from first: the
            # register's own delay is counted from there.
            for p in check.get("source_clock_path", [])[-1:] + check["source_path"]:
                point = {"pin": p["pin"], "arrival": p["arrival"] * 1e9}
                if "slew" in p:
                    point["slew"] = p["slew"] * 1e9
                if "capacitance" in p:  # only for the pins that drive a net, in pF
                    point["load"] = p["capacitance"] * 1e12
                points.append(point)
            paths.append({"slack": check["slack"] * 1e9, "check": "setup",
                          "group": check.get("path_group", ""),
                          "startpoint": check["startpoint"], "endpoint": check["endpoint"],
                          "points": points})
        return {"unit": "ns", "paths": paths}
