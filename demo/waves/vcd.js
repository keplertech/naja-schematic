// A small VCD reader for the waveform demo: the signals of one scope as
// schematic nets (their design's instance path and their name in it), and
// their values at a time. The waveform viewer draws the trace itself; this
// only answers "what is every net's value now?".

// readVcd(text, scope, top): scope: the names of the scopes down to the
// design under test ("tb/dut" as a list), top: the design's module name.
// Returns {signals, end, itemsAt(time)}.
export function readVcd(text, scope, top) {
  const byCode = new Map();   // identifier code -> {times, values, width}
  const signals = [];
  const stack = [];           // {name, module}
  const lines = text.split('\n');
  let at = 0;
  for (; at < lines.length; ++at) {
    const words = lines[at].trim().split(/\s+/);
    if (words[0] === '$scope') stack.push({name: words[2], module: words[1] === 'module'});
    else if (words[0] === '$upscope') stack.pop();
    else if (words[0] === '$var' && words[1] !== 'parameter') {
      const width = Number(words[2]);
      if (!byCode.has(words[3])) byCode.set(words[3], {times: [], values: [], width});
      if (stack.length < scope.length || scope.some((name, i) => stack[i].name !== name)) continue;
      const range = (words[5] || '').match(/^\[(-?\d+)(?::(-?\d+))?\]$/);
      signals.push({
        ...netOf(stack.slice(scope.length), words[4], top),
        wave: stack.map((s) => s.name).concat(words[4]).join('.'),
        msb: range ? Number(range[1]) : null,
        lsb: range ? Number(range[2] ?? range[1]) : null,
        changes: byCode.get(words[3])
      });
    } else if (words[0] === '$enddefinitions') { ++at; break; }
  }
  let time = 0;
  for (; at < lines.length; ++at) {
    const line = lines[at].trim();
    if (!line) continue;
    const kind = line[0];
    if (kind === '#') { time = Number(line.slice(1)); continue; }
    let value, code;
    if (kind === 'b' || kind === 'B') [value, code] = line.slice(1).split(/\s+/);
    else if ('01xXzZ'.includes(kind)) { value = kind; code = line.slice(1); }
    else continue;            // $dumpvars, $end, reals
    const changes = byCode.get(code);
    if (!changes) continue;
    changes.times.push(time);
    changes.values.push(extend(value.toUpperCase(), changes.width));
  }
  return {
    signals,
    end: time,
    itemsAt: (now) => signals.map((s) => {
      const item = {path: s.path, net: s.net, value: valueAt(s.changes, now)};
      if (s.msb !== null) { item.msb = s.msb; item.lsb = s.lsb; }
      return item;
    })
  };
}

// The net a signal is, as naja names it. A module scope is an instance. What
// is declared in a generate block is named after the block's whole path from
// the top module, joined with "_": naja has no level for the block.
function netOf(scopes, name, top) {
  const path = [];
  let full = top, inBlock = false;
  for (const s of scopes) {
    full += '_' + s.name;
    if (!s.module) { inBlock = true; continue; }
    path.push(inBlock ? full : s.name);
    inBlock = false;
  }
  return {path, net: inBlock ? full + '_' + name : name};
}

// A VCD vector value leaves out leading zeros (or repeated X, Z).
function extend(value, width) {
  const fill = value[0] === 'X' || value[0] === 'Z' ? value[0] : '0';
  return value.padStart(width, fill);
}

function valueAt(changes, now) {
  let lo = 0, hi = changes.times.length;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (changes.times[mid] <= now) lo = mid + 1; else hi = mid;
  }
  return lo ? changes.values[lo - 1] : null;
}
