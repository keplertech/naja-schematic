// Go to Source: the source references the viewer asked for (get_sources),
// taken from the replies on their way to it, each one's file asked for in
// turn (load_source). No `vscode` here: test/sources.test.js runs it alone;
// editor.js opens what it finds.
"use strict";

const REPLY = /"response"\s*:\s*"sources?_response"/;
// What names the object, echoed by sources_response.
const ADDRESS = ["kind", "id_path", "path", "terminal", "net", "term_id", "net_id", "bit"];

const ROLES = {
  declaration: "Declaration",
  model_declaration: "Definition",
  legacy: "Source",
};

/** `{label, file, line, found, stale, path, range, text, firstLine}` of a source_response. */
function location(reference, reply) {
  return {
    label: reference.role === "origin" ? `Origin ${(reference.index ?? 0) + 1}`
                                       : ROLES[reference.role] ?? reference.role,
    file: reference.file,
    line: reference.line,
    found: Boolean(reply.found),
    stale: Boolean(reply.stale),
    path: reply.path,
    range: range(reference, reply),
    text: reply.text ?? "",
    firstLine: reply.first_line ?? 1,
  };
}

/**
 * The reference's range as an editor's: 0-based [line, character, end line,
 * end character], the end excluded, null if the line is unknown. naja's lines
 * and columns are 1-based and inclusive, its columns count bytes; 0 is
 * unknown, and then a line is taken whole.
 */
function range(reference, reply) {
  if (!reference.line) return null;
  const first = reply.first_line ?? 1;
  const lines = (reply.text ?? "").split("\n");
  const characters = (line, bytes) => {
    const text = (lines[line - first] ?? "").replace(/\r$/, "");
    return bytes === null ? text.length
      : Buffer.from(text, "utf8").subarray(0, bytes).toString("utf8").length;
  };
  const endLine = Math.max(reference.end_line || reference.line, reference.line);
  return [reference.line - 1, characters(reference.line, Math.max(reference.column - 1, 0)),
          endLine - 1, characters(endLine, reference.end_line && reference.end_column || null)];
}

/** The sources of the last object asked about, for one netlist server. */
class SourceRequests {
  /** `send(json)`: to the server; `show(subject, locations)`: once they're all there. */
  constructor(send, show) {
    this.send = send;
    this.show = show;
    this.expected = [];  // the load_source replies to come, in order
  }

  /** Takes a reply on its way to the viewer; false if it isn't about sources. */
  take(json) {
    if (!REPLY.test(json)) return false;
    const reply = JSON.parse(json);
    if (reply.response === "sources_response") this.ask(reply);
    else if (reply.response === "source_response") this.add(reply);
    else return false;
    return true;
  }

  ask(reply) {
    const query = { subject: reply.subject, locations: [], count: 0 };
    this.last = query;
    const address = Object.fromEntries(
      ADDRESS.filter((key) => key in reply).map((key) => [key, reply[key]]));
    const seen = new Set();
    for (const reference of reply.sources ?? []) {
      // An object may name one place twice (a declaration that is its origin).
      const place = JSON.stringify(["file", "line", "column", "end_line", "end_column"]
        .map((key) => reference[key]));
      if (seen.has(place)) continue;
      seen.add(place);
      ++query.count;
      this.expected.push({ query, reference });
      const request = { ...address, request: "load_source", role: reference.role };
      if (reference.index !== undefined) request.index = reference.index;
      this.send(JSON.stringify(request));
    }
    if (!query.count) this.show(query.subject, []);
  }

  add(reply) {
    const next = this.expected.shift();
    if (!next) return;
    const { query, reference } = next;
    query.locations.push(location(reference, reply));
    // Another object was asked about meanwhile: that one's is shown.
    if (query.locations.length === query.count && query === this.last)
      this.show(query.subject, query.locations);
  }
}

module.exports = { SourceRequests, range };
