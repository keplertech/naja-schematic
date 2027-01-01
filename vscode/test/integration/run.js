// Runs suites (suites/<name>.js; all of them by default, one after the
// other) in a real VSCode, each in a window, workspace and profile of its
// own, deleted afterwards. The extension under test holds exactly the files
// the .vsix would. Environment:
// - NAJA_SCHEMATIC_TEST_PYTHON: an interpreter with the naja-schematic
//   package. The `python3` on PATH must not have it.
// - VSCODE_VERSION: the VSCode to download and run ("stable", "1.90.0"); else
//   VSCODE, an executable; else the installed macOS app; else stable.
// - PIP_NO_INDEX, PIP_FIND_LINKS: where the `install` suite's pip looks
//   (default: PyPI).
// - NAJA_SCHEMATIC_TEST_SCREENSHOTS: a directory for a screenshot of a failure.
// - VERBOSE=1: VSCode's own output.
"use strict";

const { spawn, spawnSync } = require("child_process");
const fs = require("fs");
const net = require("net");
const os = require("os");
const path = require("path");
const { downloadAndUnzipVSCode, resolveCliArgsFromVSCodeExecutablePath } =
  require("@vscode/test-electron");
const { listFiles, PackageManager } = require("@vscode/vsce");

const extension = path.join(__dirname, "../..");
const data = path.join(extension, "../tests/data");
const python = process.env.NAJA_SCHEMATIC_TEST_PYTHON;
const TIMEOUT = process.env.CI ? 240000 : 60000;

// Each suite's settings; `data`: a directory of tests/data to copy into the
// workspace; `extensions` are installed from the Marketplace; `since`: the
// oldest VSCode it runs on.
const SUITES = {
  open: { settings: { "najaSchematic.pythonPath": python } },
  controls: { settings: { "najaSchematic.pythonPath": python } },
  sources: {
    settings: { "najaSchematic.pythonPath": python, "najaSchematic.files": ["gate/alu_syn.v"],
                "najaSchematic.yosysSrc": true },
    data: "sources",
  },
  waveforms: {
    settings: { "najaSchematic.pythonPath": python, "najaSchematic.files": ["counter.sv"],
                "najaSchematic.top": "waves_top" },
    data: "waveforms", extensions: ["lramseyer.vaporview"],
    since: [1, 102],  // the oldest VSCode that extension allows
  },
  install: { settings: {}, ownPackage: true },
  "python-extension": {
    settings: { "python.defaultInterpreterPath": python },
    extensions: ["ms-python.python"], ownPackage: true,
  },
};

function installedApp() {
  const directory = "/Applications/Visual Studio Code.app/Contents/MacOS/";
  return ["Code", "Electron"].map((name) => directory + name).find((file) => fs.existsSync(file));
}

const vscodePath = async () =>
  process.env.VSCODE_VERSION ? downloadAndUnzipVSCode(process.env.VSCODE_VERSION)
    : process.env.VSCODE ?? installedApp() ?? downloadAndUnzipVSCode("stable");

const freePort = () => new Promise((resolve) => {
  const server = net.createServer().listen(0, "127.0.0.1", () => {
    const { port } = server.address();
    server.close(() => resolve(port));
  });
});

/** The packaged files, plus the tests, in `target`. */
async function stage(target) {
  const files = await listFiles({ cwd: extension, packageManager: PackageManager.None });
  for (const file of files) {
    fs.mkdirSync(path.dirname(path.join(target, file)), { recursive: true });
    fs.copyFileSync(path.join(extension, file), path.join(target, file));
  }
  fs.cpSync(path.join(extension, "test"), path.join(target, "test"), { recursive: true });
  fs.symlinkSync(path.join(extension, "node_modules"), path.join(target, "node_modules"), "junction");
}

async function run(name, vscode) {
  const suite = SUITES[name];
  const [major, minor] = (process.env.VSCODE_VERSION ?? "").split(".").map(Number);
  if (suite.since && minor !== undefined &&
      (major < suite.since[0] || (major === suite.since[0] && minor < suite.since[1]))) {
    console.log(`${name}: skipped, it needs VSCode ${suite.since.join(".")}`);
    return true;
  }
  // The real path: VSCode looks modules' extension up by it.
  const root = fs.realpathSync.native(fs.mkdtempSync(path.join(os.tmpdir(), "njs-")));
  const workspace = path.join(root, "w"), report = path.join(root, "report");
  const profile = [`--user-data-dir=${path.join(root, "u")}`,
                   `--extensions-dir=${path.join(root, "x")}`];
  try {
    await stage(path.join(root, "e"));
    fs.mkdirSync(path.join(workspace, ".vscode"), { recursive: true });
    fs.writeFileSync(path.join(workspace, ".vscode/settings.json"), JSON.stringify({
      "najaSchematic.files": ["operators.sv"], ...suite.settings,
    }));
    fs.copyFileSync(path.join(data, "sv/operators.sv"), path.join(workspace, "operators.sv"));
    if (suite.data) fs.cpSync(path.join(data, suite.data), workspace, { recursive: true });
    fs.writeFileSync(path.join(workspace, "broken.sv"), "module broken(; endmodule\n");

    if (suite.extensions) {
      const [cli, ...args] = resolveCliArgsFromVSCodeExecutablePath(vscode, { reuseMachineInstall: true });
      const { status } = spawnSync(cli, [...args, ...profile,
        ...suite.extensions.flatMap((id) => ["--install-extension", id])],
        { stdio: "inherit", shell: process.platform === "win32" });
      if (status !== 0) throw new Error("Installing extensions failed");
    }

    const port = await freePort();
    const env = { ...process.env, NAJA_SCHEMATIC_TEST_REPORT: report,
                  NAJA_SCHEMATIC_TEST_PORT: String(port), NAJA_SCHEMATIC_TEST_SUITE: name,
                  VSCODE_CLI: "1" };  // PATH as it is here, not a login shell's
    delete env.ELECTRON_RUN_AS_NODE;  // set in a VSCode terminal
    if (suite.ownPackage) {  // no checkout's package in every interpreter
      delete env.PYTHONPATH;
      delete env.NAJA_SCHEMATIC_BUNDLE;
    }
    const code = await new Promise((resolve) => {
      const child = spawn(vscode, [
        workspace, ...profile,
        `--extensionDevelopmentPath=${path.join(root, "e")}`,
        `--extensionTestsPath=${path.join(root, "e/test/integration/main.js")}`,
        `--remote-debugging-port=${port}`,
        // A covered window would stop drawing, and the viewer answering.
        "--disable-backgrounding-occluded-windows", "--disable-renderer-backgrounding",
        "--disable-workspace-trust", "--skip-welcome", "--skip-release-notes", "--disable-updates",
        // For machines with no GPU, or no sandbox: CI's.
        ...(process.env.CI ? ["--no-sandbox", "--enable-unsafe-swiftshader"] : []),
      ], { env, stdio: process.env.VERBOSE ? "inherit" : "ignore" });
      let timedOut = false;
      const timer = setTimeout(() => { timedOut = true; child.kill("SIGKILL"); }, TIMEOUT);
      child.on("error", (error) => { clearTimeout(timer); console.error(error); resolve(1); });
      child.on("close", (status, signal) => {
        clearTimeout(timer);
        resolve(timedOut ? "timed out" : status ?? signal);
      });
    });
    const text = fs.existsSync(report) ? fs.readFileSync(report, "utf8")
      : "no result (VERBOSE=1 shows VSCode's output)";
    console.log(`${name}: ${text}${code === 0 ? "" : ` [VSCode: ${code}]`}`);
    return code === 0 && text === "passed";
  } finally {
    try {
      fs.rmSync(root, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 });
    } catch (error) {
      console.warn(`Left behind: ${root} (${error.code})`);  // Windows: still in use
    }
  }
}

(async () => {
  const names = process.argv.length > 2 ? process.argv.slice(2) : Object.keys(SUITES);
  const unknown = names.find((name) => !SUITES[name]);
  if (unknown) throw new Error(`No suite ${unknown}; there are: ${Object.keys(SUITES).join(", ")}`);
  if (!python) throw new Error("Set NAJA_SCHEMATIC_TEST_PYTHON.");
  const vscode = await vscodePath();
  let passed = true;
  for (const name of names) passed = await run(name, vscode) && passed;
  process.exit(passed ? 0 : 1);
})().catch((error) => { console.error(error.message); process.exit(1); });
