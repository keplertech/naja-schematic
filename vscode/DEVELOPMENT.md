# Developing the VSCode extension

There is nothing to build: plain JavaScript, with npm packages only for tests
and packaging. The viewer bundle comes from the Python package, so the two always
match. To run a checkout's own Python side and viewer, set
`PYTHONPATH=<repo>/python` and `NAJA_SCHEMATIC_BUNDLE=<bundle>` (built with
`-DNAJA_SCHEMATIC_WASM_MODULE=ON`) in the environment VSCode is started from.

```bash
npm ci
export NAJA_SCHEMATIC_TEST_PYTHON=/path/to/venv/bin/python   # with the package installed
npm test                             # arguments, process handling, each kind of design
npm run test:integration             # in real VSCode windows
npm run test:integration -- controls # one suite of test/integration/suites
npm run package                      # the .vsix
```

`test/integration/run.js` says what else it reads from the environment.
