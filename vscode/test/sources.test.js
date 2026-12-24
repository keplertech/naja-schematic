"use strict";

const assert = require("node:assert/strict");
const test = require("node:test");
const { SourceRequests, range } = require("../src/sources");

const reference = (line, column, end_line, end_column) => ({ line, column, end_line, end_column });
const text = "module m;\r\n  assign é = a & b;\n\tnot n;\n";

test("byte columns, 1-based and inclusive, become an editor's range", () => {
  assert.deepEqual(range(reference(1, 1, 1, 6), { text }), [0, 0, 0, 6]);
  assert.deepEqual(range(reference(2, 10, 2, 11), { text }), [1, 9, 1, 10]);   // é: two bytes
  assert.deepEqual(range(reference(2, 15, 2, 19), { text }), [1, 13, 1, 18]);  // a & b
  assert.deepEqual(range(reference(1, 8, 3, 4), { text }), [0, 7, 2, 4]);
});

test("what's unknown isn't made up", () => {
  assert.equal(range(reference(0, 0, 0, 0), { text }), null);
  assert.deepEqual(range(reference(1, 0, 0, 0), { text }), [0, 0, 0, 9]);  // the line, no \r
  assert.deepEqual(range(reference(2, 3, 0, 0), { text }), [1, 2, 1, 19]);
});

test("a window of a big file keeps the file's lines", () => {
  assert.deepEqual(range(reference(502, 10, 502, 11), { text, first_line: 501 }), [501, 9, 501, 10]);
  assert.deepEqual(range(reference(9000, 4, 9000, 8), { text }), [8999, 0, 8999, 0]);
});

function requests() {
  const sent = [], shown = [];
  const sources = new SourceRequests((json) => sent.push(JSON.parse(json)),
    (subject, locations) => shown.push([subject, locations.map((l) => `${l.label} ${l.file}`)]));
  const reply = (message) => sources.take(JSON.stringify(message));
  return { sent, shown, sources, reply };
}
const source = (role, file, index) =>
  ({ role, file, line: 1, column: 1, end_line: 1, end_column: 2, ...(index !== undefined && { index }) });

test("each source of the object is asked for, then all are shown", () => {
  const { sent, shown, reply } = requests();
  assert.ok(reply({ response: "sources_response", subject: "u1/A", kind: "term", id_path: [1],
                    term_id: 0, generation: 0,
                    sources: [source("declaration", "a.v"), source("origin", "b.v", 0),
                              source("origin", "a.v", 1)] }));  // the declaration's place
  const address = { kind: "term", id_path: [1], term_id: 0, request: "load_source" };
  assert.deepEqual(sent, [{ ...address, role: "declaration" }, { ...address, role: "origin", index: 0 }]);
  assert.ok(reply({ response: "source_response", found: true, path: "/a.v", text: "x" }));
  assert.deepEqual(shown, []);
  assert.ok(reply({ response: "source_response", found: false }));
  assert.deepEqual(shown, [["u1/A", ["Declaration a.v", "Origin 1 b.v"]]]);
});

test("only the last object asked about is shown", () => {
  const { shown, reply } = requests();
  reply({ response: "sources_response", subject: "u1", sources: [source("declaration", "a.v")] });
  reply({ response: "sources_response", subject: "u2", sources: [source("declaration", "b.v")] });
  reply({ response: "source_response", found: true });
  reply({ response: "source_response", found: true });
  assert.deepEqual(shown, [["u2", ["Declaration b.v"]]]);
});

test("an object with no source, and replies about other things", () => {
  const { sent, shown, sources, reply } = requests();
  assert.ok(reply({ response: "sources_response", subject: "u1", sources: [] }));
  assert.deepEqual([sent, shown], [[], [["u1", []]]]);
  assert.equal(reply({ response: "source_ranges_response", instances: [] }), false);
  // A name holding what looks like a reply about sources.
  assert.equal(sources.take(JSON.stringify(
    { response: "terms_response", name: '"response": "source_response"' })), false);
});
